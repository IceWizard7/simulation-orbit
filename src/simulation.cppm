module;

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <format>
#include <fstream>
#include <iosfwd>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <queue>  // IWYU pragma: keep
#include <raylib.h>
#include <stop_token>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "definitions.hpp"

#if SIMULATION_HAS_NEON_SIMD
#include <arm_neon.h>
#endif

#if SIMULATION_HAS_WASM_SIMD
#include <wasm_simd128.h>
#endif

export module orbit.simulation;

import orbit.celestial_bodies;
import orbit.config;
import orbit.force_pairs;
import orbit.graph_history;
import orbit.hierarchy;
import orbit.orbital_elements;
import orbit.utils;
import orbit.vectors;

export namespace ui_data {
    struct StepProgress {
        bool busy = false;
        step_t completed = 0;
        step_t total = 0;
    };
}

struct CSVEntry {
    step_t simulated_seconds{};
    step_t step{};
    std::array<std::optional<Vec3>, NUM_CELESTIAL_BODIES> positions{};
    std::array<std::optional<Vec3>, NUM_CELESTIAL_BODIES> velocities{};
};

struct Accelerations {
    alignas(16) double x[NUM_CELESTIAL_BODIES];
    alignas(16) double y[NUM_CELESTIAL_BODIES];
    alignas(16) double z[NUM_CELESTIAL_BODIES];
};

// Rendering-only trail sample
struct OrbitSample {
    step_t step;
    Vec3 position;
};

struct SimulationCheckpoint {
    std::uint64_t id = 0;
    str label;

    // Per body
    alignas(16) double px[NUM_CELESTIAL_BODIES];
    alignas(16) double py[NUM_CELESTIAL_BODIES];
    alignas(16) double pz[NUM_CELESTIAL_BODIES];

    alignas(16) double vx[NUM_CELESTIAL_BODIES];
    alignas(16) double vy[NUM_CELESTIAL_BODIES];
    alignas(16) double vz[NUM_CELESTIAL_BODIES];

    double physical_radius_m[NUM_CELESTIAL_BODIES];
    bool enabled[NUM_CELESTIAL_BODIES];
    bool rendering_visible[NUM_CELESTIAL_BODIES];

    double gravitational_masses[NUM_CELESTIAL_BODIES];
    double original_gravitational_masses[NUM_CELESTIAL_BODIES];
    str names[NUM_CELESTIAL_BODIES];

    float draw_radii_2d[NUM_CELESTIAL_BODIES];
    float draw_radii_3d[NUM_CELESTIAL_BODIES];
    Color colors[NUM_CELESTIAL_BODIES];

    std::optional<std::size_t> texture_ids[NUM_CELESTIAL_BODIES];

    double j2[NUM_CELESTIAL_BODIES];
    double equatorial_radii[NUM_CELESTIAL_BODIES];
    Vec3 pole_axes[NUM_CELESTIAL_BODIES];

    std::uint64_t body_ids[NUM_CELESTIAL_BODIES];

    // Simulation
    step_t steps_simulated;
    int time_step;
    double run_time_seconds = 0.0;

    // Model
    runtime_config::BodySet body_set;
    runtime_config::InteractionSet interaction_set;
    bool use_j2;
    bool use_simd;
};

namespace {
    constexpr std::array<std::size_t, 1> earth_moons{10};
    constexpr std::array<std::size_t, 2> mars_moons{11, 12};
    constexpr std::array<std::size_t, 4> jupiter_moons{13, 14, 15, 16};
    constexpr std::array<std::size_t, 9> saturn_moons{17, 18, 19, 20, 21, 22, 23, 24, 25};
    constexpr std::array<std::size_t, 5> uranus_moons{26, 27, 28, 29, 30};
    constexpr std::array<std::size_t, 3> neptune_moons{31, 32, 33};
    constexpr std::array<std::size_t, 4> pluto_moons{34, 35, 36, 37};

    // Interpolates a timestamped history at non-decreasing steps in amortized O(1)
    // Linear between neighboring samples; past the newest sample it continues linearly to `head` (the current position at `head_step`)
    // nullopt outside the covered range
    class HistoryCursor {
        const std::deque<OrbitSample>& history;
        step_t head_step;
        Vec3 head;
        std::size_t k = 0; // history[k].step <= step of the last query

    public:
        HistoryCursor(const std::deque<OrbitSample>& history, const step_t head_step, const Vec3& head)
        : history(history), head_step(head_step), head(head) {
        }

        [[nodiscard]] std::optional<Vec3> at(const step_t step) {
            if (history.empty() || step < history.front().step || step > head_step) return std::nullopt;

            const OrbitSample& newest = history.back();
            if (step >= newest.step) {
                if (head_step == newest.step) return newest.position;
                const double t = static_cast<double>(step - newest.step) / static_cast<double>(head_step - newest.step);
                return newest.position + (head - newest.position) * t;
            }

            // step < newest.step, so history[k + 1] stays in range
            while (history[k + 1].step < step) k++;

            const OrbitSample& a = history[k];
            const OrbitSample& b = history[k + 1];
            if (b.step == step) return b.position;
            const double t = static_cast<double>(step - a.step) / static_cast<double>(b.step - a.step);
            return a.position + (b.position - a.position) * t;
        }
    };

    // Walks a history's steps in increasing order; calls f(step) for every sample with lo < step < hi
    class StepWalker {
        const std::deque<OrbitSample>& history;
        std::size_t k = 0;

    public:
        explicit StepWalker(const std::deque<OrbitSample>& history) : history(history) {
        }

        void for_each_between(const step_t lo, const step_t hi, auto&& f) {
            while (k < history.size() && history[k].step <= lo) k++;
            while (k < history.size() && history[k].step < hi) f(history[k++].step);
        }
    };

    // Ancestor just below a root (ex. Earth for the Moon, Earth for Earth); roots return themselves
    [[nodiscard]] std::size_t local_system_root(const Hierarchy& h, std::size_t i) {
        // Terminates: every host is strictly heavier, so the chain can't loop
        while (h.host[i] && h.host[*h.host[i]]) i = *h.host[i];
        return i;
    }

    // Same planet-level system right now (planet + its moons, sibling moons), from the dynamic hierarchy Roots (ex. the Sun) belong to no local system
    [[nodiscard]] bool share_local_system(const Hierarchy& h, const std::size_t a, const std::size_t b) {
        return h.host[a] && h.host[b] && local_system_root(h, a) == local_system_root(h, b);
    }

    inline std::mutex step_progress_mutex;
    inline ui_data::StepProgress step_progress;

    void set_step_progress(const ui_data::StepProgress& progress) {
        std::lock_guard lock(step_progress_mutex);
        step_progress = progress;
    }
}

#if SIMD_PLATFORM_SUPPORTED
namespace {
    struct PackedBodies {
        alignas(16) double x[NUM_CELESTIAL_BODIES];
        alignas(16) double y[NUM_CELESTIAL_BODIES];
        alignas(16) double z[NUM_CELESTIAL_BODIES];
        alignas(16) double gm[NUM_CELESTIAL_BODIES];
        std::size_t slot[NUM_CELESTIAL_BODIES];
        std::size_t count = 0;

        void pack_enabled_bodies(const CelestialBodies& bodies) {
            count = 0;

            for (std::size_t s = 0; s < NUM_CELESTIAL_BODIES; ++s) {
                if (!bodies.enabled[s]) continue;

                const std::size_t k = count++;

                x[k] = bodies.pos_x[s];
                y[k] = bodies.pos_y[s];
                z[k] = bodies.pos_z[s];
                gm[k] = bodies.gravitational_masses[s];
                slot[k] = s;
            }
        }
    };
}
#endif

#if SIMULATION_HAS_NEON_SIMD
namespace {
    Accelerations compute_accelerations_full_neon(const PackedBodies& p) {
        Accelerations a{};

        const auto one = vdupq_n_f64(1.0);

        for (std::size_t i = 0; i < p.count; ++i) {
            // Copy values into both lanes
            const auto xi = vdupq_n_f64(p.x[i]);
            const auto yi = vdupq_n_f64(p.y[i]);
            const auto zi = vdupq_n_f64(p.z[i]);
            const auto gm_i = vdupq_n_f64(p.gm[i]);

            // Creates 3 SIMD accumulators
            auto sum_x = vdupq_n_f64(0.0);
            auto sum_y = vdupq_n_f64(0.0);
            auto sum_z = vdupq_n_f64(0.0);

            std::size_t j = i + 1;

            for (; j + 1 < p.count; j += 2) {
                // Lane 0: Pair (i, j), Lane 1: Pair (i, j+1)
                const auto dx = vsubq_f64(vld1q_f64(p.x + j), xi);
                const auto dy = vsubq_f64(vld1q_f64(p.y + j), yi);
                const auto dz = vsubq_f64(vld1q_f64(p.z + j), zi);

                const auto r2 = vaddq_f64(
                    vaddq_f64(vmulq_f64(dx, dx), vmulq_f64(dy, dy)),
                    vmulq_f64(dz, dz)
                );

                const auto inv_r3 = vdivq_f64(
                    one,
                    vmulq_f64(r2, vsqrtq_f64(r2))
                );

                const auto factor_i = vmulq_f64(vld1q_f64(p.gm + j), inv_r3);
                const auto factor_j = vmulq_f64(gm_i, inv_r3);

                auto update_axis = [&](double* accelerations,
                                       const float64x2_t delta,
                                       float64x2_t& sum_i) {
                    sum_i = vaddq_f64(sum_i, vmulq_f64(delta, factor_i));

                    // Retroactive effect on j and j + 1
                    vst1q_f64(
                        accelerations + j,
                        vsubq_f64(
                            vld1q_f64(accelerations + j),
                            vmulq_f64(delta, factor_j)
                        )
                    );
                };

                update_axis(a.x, dx, sum_x);
                update_axis(a.y, dy, sum_y);
                update_axis(a.z, dz, sum_z);
            }

            // Add 2 lanes together
            a.x[i] += vaddvq_f64(sum_x);
            a.y[i] += vaddvq_f64(sum_y);
            a.z[i] += vaddvq_f64(sum_z);

            // If there are still indexes remaining
            if (j < p.count) {
                const double dx = p.x[j] - p.x[i];
                const double dy = p.y[j] - p.y[i];
                const double dz = p.z[j] - p.z[i];

                const double r2 = dx * dx + dy * dy + dz * dz;
                const double inv_r3 = 1.0 / (r2 * std::sqrt(r2));

                const double factor_i = p.gm[j] * inv_r3;
                const double factor_j = p.gm[i] * inv_r3;

                a.x[i] += dx * factor_i;
                a.y[i] += dy * factor_i;
                a.z[i] += dz * factor_i;

                a.x[j] -= dx * factor_j;
                a.y[j] -= dy * factor_j;
                a.z[j] -= dz * factor_j;
            }
        }

        return a;
    }
}
#endif

#if SIMULATION_HAS_WASM_SIMD
namespace {
    Accelerations compute_accelerations_full_wasm(const PackedBodies& p) {
        Accelerations a{};

        const auto one = wasm_f64x2_splat(1.0);

        for (std::size_t i = 0; i < p.count; ++i) {
            // Copy values into both lanes
            const auto xi = wasm_f64x2_splat(p.x[i]);
            const auto yi = wasm_f64x2_splat(p.y[i]);
            const auto zi = wasm_f64x2_splat(p.z[i]);
            const auto gm_i = wasm_f64x2_splat(p.gm[i]);

            // Creates 3 SIMD accumulators
            auto sum_x = wasm_f64x2_splat(0.0);
            auto sum_y = wasm_f64x2_splat(0.0);
            auto sum_z = wasm_f64x2_splat(0.0);

            std::size_t j = i + 1;

            for (; j + 1 < p.count; j += 2) {
                // Lane 0: Pair (i, j), Lane 1: Pair (i, j+1)
                const auto dx = wasm_f64x2_sub(wasm_v128_load(p.x + j), xi);
                const auto dy = wasm_f64x2_sub(wasm_v128_load(p.y + j), yi);
                const auto dz = wasm_f64x2_sub(wasm_v128_load(p.z + j), zi);

                const auto r2 = wasm_f64x2_add(
                    wasm_f64x2_add(wasm_f64x2_mul(dx, dx), wasm_f64x2_mul(dy, dy)),
                    wasm_f64x2_mul(dz, dz)
                );

                const auto inv_r3 = wasm_f64x2_div(
                    one,
                    wasm_f64x2_mul(r2, wasm_f64x2_sqrt(r2))
                );

                const auto factor_i = wasm_f64x2_mul(wasm_v128_load(p.gm + j), inv_r3);
                const auto factor_j = wasm_f64x2_mul(gm_i, inv_r3);

                auto update_axis = [&](double* accelerations,
                                       const v128_t delta,
                                       v128_t& sum_i) {
                    sum_i = wasm_f64x2_add(sum_i, wasm_f64x2_mul(delta, factor_i));

                    // Retroactive effect on j and j + 1
                    wasm_v128_store(
                        accelerations + j,
                        wasm_f64x2_sub(
                            wasm_v128_load(accelerations + j),
                            wasm_f64x2_mul(delta, factor_j)
                        )
                    );
                };

                update_axis(a.x, dx, sum_x);
                update_axis(a.y, dy, sum_y);
                update_axis(a.z, dz, sum_z);
            }

            // Add 2 lanes together
            a.x[i] += wasm_f64x2_extract_lane(sum_x, 0) + wasm_f64x2_extract_lane(sum_x, 1);
            a.y[i] += wasm_f64x2_extract_lane(sum_y, 0) + wasm_f64x2_extract_lane(sum_y, 1);
            a.z[i] += wasm_f64x2_extract_lane(sum_z, 0) + wasm_f64x2_extract_lane(sum_z, 1);

            // If there are still indexes remaining
            if (j < p.count) {
                const double dx = p.x[j] - p.x[i];
                const double dy = p.y[j] - p.y[i];
                const double dz = p.z[j] - p.z[i];

                const double r2 = dx * dx + dy * dy + dz * dz;
                const double inv_r3 = 1.0 / (r2 * std::sqrt(r2));

                const double factor_i = p.gm[j] * inv_r3;
                const double factor_j = p.gm[i] * inv_r3;

                a.x[i] += dx * factor_i;
                a.y[i] += dy * factor_i;
                a.z[i] += dz * factor_i;

                a.x[j] -= dx * factor_j;
                a.y[j] -= dy * factor_j;
                a.z[j] -= dz * factor_j;
            }
        }

        return a;
    }
}
#endif

export namespace ui_data {
    struct DiagnosticsBaseline {
        double total_energy = 0.0;
        Vec3 linear_momentum{};
        Vec3 barycenter{};
        step_t steps_simulated = 0;
    };

    struct CheckpointInfo {
        step_t id = 0;
        double simulated_seconds = 0;
        str label;
    };

    // Immutable, render-ready view of the system
    // Producer: simulation thread, Consumer: renderer thread
    // Positions & orbit points: Relative to the center body => renderer thread can re-project them under the current zoom every frame
    struct RenderSnapshot {
        struct Body {
            std::uint64_t id = 0;
            str name;
            Vec3 relative_position;
            Vec3 absolute_position;
            Vec3 velocity;
            double mass;
            double physical_radius_m = 0;
            float radius_2d = 0;
            float radius_3d = 0;
            std::optional<Color> color;
            std::optional<std::size_t> texture_id;
            bool rendering_visible = false;

            double gravitational_parameter = 0; // GM (m^3/s^2), the model parameter; mass = GM / G
            double j2 = 0;
            double j2_reference_radius_m = 0; // Equatorial reference radius of the J2 term (!= physical_radius_m)
            Vec3 pole_axis{}; // Unit spin axis, stored J2000 ecliptic frame
        };

        struct Orbit {
            std::vector<Vec3> points;
            std::optional<Color> color;
        };

        std::array<std::optional<Body>, NUM_CELESTIAL_BODIES> bodies;
        std::array<Orbit, NUM_CELESTIAL_BODIES> orbits;
        std::size_t max_orbit_points_used = 0;
        std::vector<CheckpointInfo> checkpoints;

        Vec3 linear_momentum{};
        Vec3 baseline_linear_momentum{};
        Vec3 momentum_drift{};

        double total_energy = 0;
        double baseline_energy = 0.0;
        double energy_drift = 0.0;

        Vec3 barycenter{};
        Vec3 expected_barycenter{};
        Vec3 barycenter_drift{};
        bool barycenter_valid = false;
        Hierarchy hierarchy;

        std::size_t center_index = config::NO_BODY;
        step_t step = 0; // Step at which this state was captured (consistent with all body fields)
        std::uint64_t publication = 0; // Unique per publish_snapshot(); Caches compare this, not addresses
    };

    struct UpdateBodyCommand {
        std::size_t i;
        std::uint64_t body_id;
        std::optional<std::size_t> reference_index;

        std::optional<double> mass;
        std::optional<double> px, py, pz;
        std::optional<double> vx, vy, vz;

        std::optional<str> name;
        std::optional<double> physical_radius_m;
        std::optional<Color> color;

        bool disable_rendering = false;
        bool enable_rendering = false;

        std::optional<std::size_t> texture_id; // Set
        bool clear_texture = false; // Remove (back to color)
    };

    // Computed on the simulation thread from the current state (the snapshot may be several steps old)
    struct CircularizeCommand {
        std::size_t i;
        std::size_t reference_index; // Required: Circular only means something relative to a host
        bool include_moons = false; // User's wish; The simulation thread checks can_merge itself
    };

    struct CreateBodyCommand {
        std::optional<std::size_t> reference_index;
        Vec3 position{}, velocity{};
        double mass;
        double physical_radius_m = 0;
        str name;
        Color color = BLACK;
        std::optional<std::size_t> texture_id; // Default: drawn with color instead of texture
    };

    struct DeleteBodyCommand {
        std::size_t i;
        std::uint64_t body_id;
    };

    struct CaptureCheckpoint {
    };

    struct RestoreCheckpoint {
        step_t id;
    };

    struct DeleteCheckpoint {
        step_t id;
    };

    struct RenameCheckpoint {
        step_t id;
        str new_label;
    };

    struct StepN {
        step_t n;
    };

    struct ClearGraphs {
    };

    struct Oblateness {
        double j2 = 0;
        double reference_radius_m = 0;
        Vec3 pole{}; // Unit vector, stored J2000 ecliptic frame
    };

    // 3 JSON states per optional field: Key missing -> catalog (custom: default); null -> explicitly none; value
    struct ImportedBody {
        std::optional<std::size_t> catalog_index; // std::nullopt: Custom body
        str name;
        double gravitational_parameter = 0;
        Vec3 position, velocity;

        std::optional<double> radius_m;
        std::optional<std::optional<Oblateness>> oblateness;
        std::optional<std::optional<Color>> color;
        bool visible = true;

        // Parsed: missing = catalog/custom default, std::nullopt inside: explicitly none, string: file to load
        std::optional<std::optional<str>> texture_path;

        // Resolved on the renderer thread by import_state_text (GL upload); the simulation thread only reads this
        std::optional<std::optional<std::size_t>> texture_id;
    };

    struct ImportStateCommand {
        std::vector<ImportedBody> bodies;
        step_t steps_simulated = 0;
        str label; // Checkpoint label, ex. "Imported: state_step123.json"
    };

    using SimulationCommand = std::variant<
        UpdateBodyCommand,
        CircularizeCommand,

        CaptureCheckpoint,
        RestoreCheckpoint,
        ImportStateCommand,
        DeleteCheckpoint,
        RenameCheckpoint,

        StepN,
        ClearGraphs,

        CreateBodyCommand,
        DeleteBodyCommand
    >;


    struct SimulationCommandQueue {
    private:
        std::queue<SimulationCommand> queue;
        std::mutex mtx;

    public:
        // By value: temporaries/std::move'd commands are moved twice (cheap), lvalues copied once
        void push(SimulationCommand cmd) {
            std::lock_guard lock(mtx);
            queue.push(std::move(cmd));
        }

        std::optional<SimulationCommand> try_pop() {
            std::lock_guard lock(mtx);

            if (queue.empty()) return std::nullopt;

            std::optional cmd = std::move(queue.front()); // Move out
            queue.pop();

            return cmd;
        }
    };

    inline SimulationCommandQueue simulation_command_queue;

    bool request_steps(const step_t count) {
        std::lock_guard lock(step_progress_mutex);

        // Defensive: Current callers already reject 0, but request_steps is the queue's public entry point
        // ReSharper disable once CppDFAConstantConditions
        if (count == 0 || step_progress.busy || config::timer.is_running()) {
            return false;
        }

        step_progress = {
            .busy      = true,
            .completed = 0,
            .total     = count
        };

        simulation_command_queue.push(StepN{.n = count});
        return true;
    }

    StepProgress get_step_progress() {
        std::lock_guard lock(step_progress_mutex);
        return step_progress;
    }
}

export namespace ui_helpers {
    [[nodiscard]] inline double simulated_years() {
        return static_cast<double>(config::steps_simulated.load()) * runtime_config::time_step /
               config::SECONDS_PER_YEAR;
    }
}

namespace simulation {
    // Generated by python3 analyze.py code; Rendering periods use NASA/NSSDCA Fact Sheets
    // Period source URLs and access date are documented in analyze.py (fix_code)
    export CelestialBodies celestial_bodies{
        std::array<CelestialBodyInit, NUM_CATALOG_BODIES>{
            {
                {"Sun", {5.254258484891016e8, -8.691526594804802e8, -1.013312408460682e7}, {1.486418097392948e1, 1.867348026651063e0, -4.030379227978539e-1}, 1.3271244004193937e+20, 695700000.0, 10, 0.02, (Color){255, 230, 40, 255}, "resources/sun.jpg"},
                {"Mercury", {-3.863295206424535e10, 3.095205136713375e10, 6.195274889256019e9}, {-4.061253084483177e4, -3.574724011520127e4, 8.385974494151380e2}, 22031868550000.0, 2439400.0, 5, 0.01, (Color){150, 150, 150, 255}, "resources/mercury.jpg"},
                {"Venus", {-9.442641552608661e10, 4.918920270156867e10, 6.142101433096975e9}, {-1.646745669837079e4, -3.114773688845666e4, 5.450657096441862e2}, 324858592000000.0, 6051840.0, 5, 0.01, (Color){245, 190, 70, 255}, "resources/venus.jpg"},
                {"Earth", {-3.821000604658472e10, 1.410274684528763e11, 5.275940805160999e7}, {-2.920909465286638e4, -7.960531594616490e3, -6.079433916260868e0}, 398600435436000.0, 6371010.0, 5, 0.01, (Color){40, 120, 204, 255}, "resources/earth.jpg", 0.00108263, 6378136.6, {0.00000000, 0.39777716, 0.91748206}},
                {"Mars", {-1.603072902891413e11, -1.693943532268408e11, 4.939584574298635e8}, {1.848810083914610e4, -1.467137544186248e4, -7.687147050137604e2}, 42828375662000.0, 3389920.0, 5, 0.01, (Color){220, 60, 40, 255}, "resources/mars.jpg", 0.00196045, 3396190.0, {0.44615053, -0.05550828, 0.89323487}},
                {"Jupiter", {-6.174066213916292e9, 7.669935543317993e11, -2.919675836705565e9}, {-1.321414969549137e4, 4.963533982492354e2, 2.948696326167778e2}, 1.266865319e+17, 69911000.0, 8, 0.016, (Color){220, 150, 85, 255}, "resources/jupiter.jpg", 0.014736, 71492000.0, {-0.01459926, -0.03581847, 0.99925167}},
                {"Saturn", {-8.515017102896239e11, 1.061724056177945e12, 1.475763099241823e10}, {-8.067709138805704e3, -6.064681250795719e3, 4.267881978436692e2}, 3.7931206234e+16, 58232000.0, 8, 0.016, (Color){235, 205, 120, 255}, "resources/saturn.jpg", 0.016298, 60268000.0, {0.08547883, 0.46244168, 0.88251972}},
                {"Uranus", {-2.732875467120085e12, 1.447663723744908e11, 3.619086410308249e10}, {-4.165944517727502e2, -7.115869467058308e3, -2.130718237900275e1}, 5793950610300000.0, 25362000.0, 8, 0.016, (Color){80, 220, 220, 255}, "resources/uranus.jpg", 0.00334343, 25559000.0, {-0.21199958, -0.96798900, 0.13436320}},
                {"Neptune", {-3.037152106379823e12, -3.366575290468045e12, 1.392493881819084e11}, {4.002400188245791e3, -3.608893091439345e3, -1.753848336826191e1}, 6835099970000000.0, 24624000.0, 8, 0.016, (Color){40, 80, 230, 255}, "resources/neptune.jpg", 0.003411, 24764000.0, {0.35588326, -0.30681030, 0.88273130}},
                {"Pluto", {5.435493283758588e12, -2.498597656155004e12, -1.304284834205698e12}, {2.629139130853487e3, 3.571607925259364e3, -1.120892268633253e3}, 869326000000.0, 1188300.0, 5, 0.01, (Color){185, 155, 130, 255}},
                {"Moon", {-3.782417827609404e10, 1.411362073094813e11, 3.993214356346428e7}, {-2.943549761633117e4, -7.016310635821375e3, 7.358756789024357e1}, 4902800066000.0, 1737530.0, 5, 0.01, (Color){200, 200, 200, 255}, "resources/moon.jpg"},
                {"Phobos", {-1.603144727827997e11, -1.693895510926101e11, 4.979424081231654e8}, {1.748181894901772e4, -1.648636466442317e4, -4.084555018062686e2}, 708754.6066894452, 11058.402868477722, 3, 0.006, (Color){105, 93, 82, 255}},
                {"Deimos", {-1.603285635818097e11, -1.693959085793375e11, 5.037242108345851e8}, {1.852373428359592e4, -1.601519698639884e4, -9.046220102407760e2}, 96155.69648120314, 6203.050874487248, 3, 0.006, (Color){139, 118, 99, 255}},
                {"Io", {-6.233966160638074e9, 7.665746591434332e11, -2.935518177157819e9}, {3.880765477003187e3, -1.934781545909256e3, 4.632707592579830e2}, 5959915500000.0, 1821490.0, 5, 0.01, (Color){240, 197, 79, 255}, "resources/io.jpg"},
                {"Europa", {-5.524824063946516e9, 7.668193677270226e11, -2.921204185672104e9}, {-9.538034154701794e3, 1.370099415341497e4, 8.680637549578591e2}, 3202712100000.0, 1560800.0, 5, 0.01, (Color){210, 199, 174, 255}, "resources/europa.jpg"},
                {"Ganymede", {-5.723547525943480e9, 7.660214110618627e11, -2.944168016637921e9}, {-3.356350373049795e3, 5.063255070955623e3, 5.911561261992728e2}, 9887832800000.0, 2631200.0, 5, 0.01, (Color){139, 126, 112, 255}, "resources/ganymede.jpg"},
                {"Callisto", {-6.727058694929393e9, 7.687975581029507e11, -2.865250786776066e9}, {-2.101874814219247e4, -1.952231661511678e3, 1.802771219350360e2}, 7179283400000.0, 2410300.0, 5, 0.01, (Color){76, 66, 60, 255}, "resources/callisto.jpg"},
                {"Mimas", {-8.516636581629769e11, 1.061807980517000e12, 1.472360319106400e10}, {-1.474897014376366e4, -1.697383155305549e4, 6.853184301229338e3}, 2503489000.0, 198800.0, 3, 0.006, (Color){207, 208, 197, 255}},
                {"Enceladus", {-8.515107031148618e11, 1.061512709436290e12, 1.486921881305206e10}, {4.450800374170360e3, -6.989483977905879e3, -2.979779046934832e2}, 7210367000.0, 252300.0, 3, 0.006, (Color){231, 240, 242, 255}},
                {"Tethys", {-8.512188824985989e11, 1.061642053707790e12, 1.476698511971587e10}, {-5.115510688254963e3, 3.511397721990353e3, -4.909965695299988e3}, 41210000000.0, 536300.0, 3, 0.006, (Color){202, 203, 191, 255}},
                {"Dione", {-8.518781555267210e11, 1.061732633450093e12, 1.478965692075050e10}, {-7.858318030862320e3, -1.494278928583686e4, 5.057131541893256e3}, 73116000000.0, 562500.0, 3, 0.006, (Color){190, 190, 180, 255}},
                {"Rhea", {-8.512081243267576e11, 1.061324823121111e12, 1.493666597036761e10}, {-1.049824839418538e3, -2.120834237853587e3, -2.262008728035155e3}, 153940000000.0, 764500.0, 3, 0.006, (Color){180, 180, 170, 255}},
                {"Titan", {-8.522235383588899e11, 1.062636909412597e12, 1.435545804601282e10}, {-1.243404316489154e4, -8.910715502593630e3, 2.274078165657974e3}, 8978140000000.0, 2575500.0, 5, 0.01, (Color){201, 141, 71, 255}},
                {"Hyperion", {-8.498936584797186e11, 1.061657170549778e12, 1.463885077849942e10}, {-8.302698690947226e3, -1.957528662676872e3, -1.687587676827684e3}, 370500000.0, 133000.0, 3, 0.006, (Color){136, 99, 70, 255}},
                {"Iapetus", {-8.500748912276926e11, 1.058599343338804e12, 1.540162810358328e10}, {-5.123261858488538e3, -4.828112583515693e3, -4.944844931578785e2}, 120520000000.0, 734500.0, 3, 0.006, (Color){154, 137, 108, 255}},
                {"Phoebe", {-8.596026791222472e11, 1.074004499023409e12, 1.536507341007924e10}, {-6.776370060222495e3, -5.315086922292050e3, 4.729529789854172e2}, 554800000.0, 106600.0, 3, 0.006, (Color){71, 68, 67, 255}},
                {"Ariel", {-2.732926592440873e12, 1.448027471019274e11, 3.637137283902641e10}, {4.757137601380178e3, -8.020697343188287e3, 1.624044551554098e3}, 83430000000.0, 578897.9066892539, 3, 0.006, (Color){188, 203, 205, 255}},
                {"Umbriel", {-2.732675563041831e12, 1.447467928691133e11, 3.636333632755692e10}, {2.493028286681002e3, -8.245372951301391e3, -3.520939634330069e3}, 85400000000.0, 584700.0, 3, 0.006, (Color){79, 85, 91, 255}},
                {"Titania", {-2.732787677630899e12, 1.448064216307254e11, 3.661602093365331e10}, {3.070103306269134e3, -7.968837078556122e3, -6.678648147948683e2}, 222800000000.0, 788900.0, 3, 0.006, (Color){150, 153, 160, 255}},
                {"Oberon", {-2.732558933353387e12, 1.447666066918093e11, 3.668055480000018e10}, {2.150769994181039e3, -7.902392191027546e3, -1.675388617524444e3}, 205340000000.0, 761400.0, 3, 0.006, (Color){102, 97, 92, 255}},
                {"Miranda", {-2.732777161966636e12, 1.447492623984428e11, 3.627381035799313e10}, {3.688720362717225e3, -8.339561536683586e3, -5.153670218630429e3}, 4300000000.0, 235679.89734197358, 3, 0.006, (Color){169, 174, 163, 255}},
                {"Triton", {-3.036849327642753e12, -3.366751911600176e12, 1.391945940467093e11}, {1.719779322935817e3, -7.085360285245934e3, -1.421920964079227e3}, 1428495000000.0, 1352600.0, 5, 0.01, (Color){194, 190, 183, 255}},
                {"Nereid", {-3.038398735205438e12, -3.359192069808491e12, 1.397450502344244e11}, {3.562841709325018e3, -4.230299935844265e3, -8.167482805650472e1}, 2070000000.0, 170000.0, 3, 0.006, (Color){164, 171, 174, 255}},
                {"Proteus", {-3.037148682780139e12, -3.366463893257564e12, 1.392870454662285e11}, {-3.159672291805094e3, -4.248840637528186e3, 2.515053078162541e3}, 2580000000.0, 208000.0, 3, 0.006, (Color){89, 91, 89, 255}},
                {"Charon", {5.435507571739943e12, -2.498585169590914e12, -1.304289714788928e12}, {2.649794155054928e3, 3.470637020560921e3, -1.318807330374422e3}, 106100000000.0, 606000.0, 3, 0.006, (Color){126, 117, 109, 255}},
                {"Nix", {5.435506231426013e12, -2.498562926832713e12, -1.304251732310032e12}, {2.730701004502762e3, 3.613724687258064e3, -1.230248067585195e3}, 1496000.0, 18000.0, 3, 0.006, (Color){184, 183, 175, 255}},
                {"Hydra", {5.435541905260762e12, -2.498564246715345e12, -1.304315503974369e12}, {2.619335786799016e3, 3.486905755936516e3, -1.240844499188735e3}, 2010000.0, 18500.0, 3, 0.006, (Color){164, 165, 157, 255}},
                {"Kerberos", {5.435454730070845e12, -2.498637906440255e12, -1.304282146787419e12}, {2.598784079825089e3, 3.601093273190158e3, -1.023177596881631e3}, 60380.0, 6000.0, 3, 0.006, (Color){84, 80, 78, 255}},
            }
        }
    };

    // Shared; produced by simulation thread, read by renderer thread
    inline std::mutex snapshot_lock; // Held only for the pointer swap (nanoseconds)
    inline std::shared_ptr<const ui_data::RenderSnapshot> published_snapshot;

    // Used for research models
    export constexpr std::array planetary_systems{
        PlanetarySystem{.parent_index = 3, .moon_indices = earth_moons},
        PlanetarySystem{.parent_index = 4, .moon_indices = mars_moons},
        PlanetarySystem{.parent_index = 5, .moon_indices = jupiter_moons},
        PlanetarySystem{.parent_index = 6, .moon_indices = saturn_moons},
        PlanetarySystem{.parent_index = 7, .moon_indices = uranus_moons},
        PlanetarySystem{.parent_index = 8, .moon_indices = neptune_moons},
        PlanetarySystem{.parent_index = 9, .moon_indices = pluto_moons},
    };

    inline std::vector<CSVEntry> csv_data;

    // Rendering-only trail histories with explicit steps
    // (primary samples are adaptive, so the step can't be reconstructed from the index)
    // see the ORBIT_* constants in config.hpp
    inline std::array<std::deque<OrbitSample>, NUM_CELESTIAL_BODIES> orbit_history;
    inline std::array<std::deque<OrbitSample>, NUM_CELESTIAL_BODIES> orbit_center_reference_history;
    inline std::optional<Accelerations> accelerations_at_current_positions;

    // Primary sampling: velocity-direction turn (rad) since each body's last sample, measured relative to its
    // dynamic host from the latest hierarchy (stale by at most one publication, which is fine for sampling)
    inline std::array<double, NUM_CELESTIAL_BODIES> orbit_turn_since_sample{};
    inline std::array<std::optional<std::size_t>, NUM_CELESTIAL_BODIES> orbit_sampling_host{};
    inline step_t orbit_max_gap_steps = 1;

    // Coarse center-reference sampling (fixed cadence)
    inline step_t orbit_center_reference_sample_every_steps = 1;
    inline std::size_t orbit_center_reference_max_points = 2;

    inline std::uint64_t next_checkpoint_id = 0;
    inline std::vector<SimulationCheckpoint> checkpoints;

    inline ui_data::DiagnosticsBaseline diagnostics_baseline;

    export inline GraphHistory graph_history;

    // CSV
    std::ofstream live_csv_file;
    std::optional<step_t> last_csv_sample_step;
    bool csv_output_initialized = false;
    bool live_csv_write_failed = false;

    CSVEntry capture_csv_entry() {
        CSVEntry entry;
        entry.step = config::steps_simulated.load();
        entry.simulated_seconds = entry.step * static_cast<step_t>(runtime_config::time_step);

        for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;
            entry.positions[i] = celestial_bodies.position(i);
            entry.velocities[i] = celestial_bodies.velocity(i);
        }

        return entry;
    }

    void write_csv_header(std::ostream& output) {
        output << "step,";
        output << "simulated_seconds";
        for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;
            output << ',' << celestial_bodies.names[i] << "_position_x"
                << ',' << celestial_bodies.names[i] << "_position_y"
                << ',' << celestial_bodies.names[i] << "_position_z"
                << ',' << celestial_bodies.names[i] << "_velocity_x"
                << ',' << celestial_bodies.names[i] << "_velocity_y"
                << ',' << celestial_bodies.names[i] << "_velocity_z";
        }
        output << '\n';
    }

    void write_csv_entry(std::ostream& output, const CSVEntry& entry) {
        output << entry.step << "," << entry.simulated_seconds;

        for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
            const auto& position = entry.positions[i];
            const auto& velocity = entry.velocities[i];

            if (!position.has_value()) continue;
            if (!velocity.has_value()) continue;

            output << ',' << position->x
                << ',' << position->y
                << ',' << position->z
                << ',' << velocity->x
                << ',' << velocity->y
                << ',' << velocity->z;
        }

        output << '\n';
    }

    bool report_live_csv_write_failure(const step_t step) {
        if (!live_csv_write_failed) {
            std::cerr << "Error: Failed to write CSV sample at step " << step
                << " to " << *runtime_config::csv_path << ".\n";
            live_csv_write_failed = true;
        }
        return false;
    }

    bool record_csv_sample(const bool force) {
        if (!csv_output_initialized || !runtime_config::csv_path.has_value()) return true;
        if (live_csv_write_failed) return false;

        const step_t step = config::steps_simulated.load();
        if (last_csv_sample_step.has_value() && *last_csv_sample_step == step) return true;

        if (!force) {
            if (!runtime_config::sample_csv_data_every_steps.has_value()) return true;

            const step_t cadence = *runtime_config::sample_csv_data_every_steps;
            if (cadence == 0 || step % cadence != 0) return true;
        }

        const CSVEntry entry = capture_csv_entry();
        if (runtime_config::csv_live) {
            write_csv_entry(live_csv_file, entry);
            live_csv_file.flush();
            if (!live_csv_file) return report_live_csv_write_failure(step);
        } else {
            csv_data.push_back(entry);
        }

        last_csv_sample_step = step;
        return true;
    }

    std::array<std::optional<PointMass>, NUM_CELESTIAL_BODIES> current_point_masses() {
        std::array<std::optional<PointMass>, NUM_CELESTIAL_BODIES> result;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (celestial_bodies.enabled[i]) {
                result[i] = PointMass{
                    .position = celestial_bodies.position(i),
                    .velocity = celestial_bodies.velocity(i),
                    .mass     = celestial_bodies.gravitational_masses[i] / GRAVITATIONAL_CONSTANT
                };
            }
        }

        return result;
    }

    void save_orbit_points() {
        // Trails are rendering-only; headless runs never draw them
        if (runtime_config::headless) return;

        const step_t step = config::steps_simulated.load();

        // Velocity-direction turn per primary sample (1024 samples per circular orbit)
        constexpr double TURN_PER_SAMPLE = 2.0 * std::numbers::pi / config::ORBIT_POINTS_PER_REVOLUTION;

        // Endpoint accelerations of the step that just finished (absent at step 0 and after edits/restores)
        const Accelerations* acc = accelerations_at_current_positions ? &*accelerations_at_current_positions : nullptr;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            if (step % orbit_center_reference_sample_every_steps == 0) {
                auto& center_reference_history = orbit_center_reference_history[i];
                center_reference_history.push_back({.step = step, .position = celestial_bodies.position(i)});

                if (center_reference_history.size() > orbit_center_reference_max_points) {
                    center_reference_history.pop_front();
                }
            }

            if (acc) {
                // Turning rate of the velocity direction: ω = |v × a| / |v|² (circular orbit: ω = 2π/T)
                // Relative to the host: the Moon's inertial path is almost Earth's and barely curves
                Vec3 v = celestial_bodies.velocity(i);
                Vec3 a{acc->x[i], acc->y[i], acc->z[i]};

                if (const auto host = orbit_sampling_host[i]; host && celestial_bodies.enabled[*host]) {
                    v -= celestial_bodies.velocity(*host);
                    a -= Vec3{acc->x[*host], acc->y[*host], acc->z[*host]};
                }

                const double v_squared = v.dot(v);
                const double turn = v.cross(a).length() / v_squared * runtime_config::time_step;
                if (v_squared > 0.0 && std::isfinite(turn)) orbit_turn_since_sample[i] += turn;
            }

            auto& history = orbit_history[i];

            const bool due = history.empty()
                             || orbit_turn_since_sample[i] >= TURN_PER_SAMPLE
                             || step - history.back().step >= orbit_max_gap_steps;
            if (!due) continue;

            history.push_back({.step = step, .position = celestial_bodies.position(i)});
            orbit_turn_since_sample[i] = 0.0;

            if (history.size() > config::ORBIT_MAX_POINTS) {
                history.pop_front();
            }
        }
    }

    // Must run after CLI parsing (needs the final time step) and before the first simulate_step
    export void initialize_orbit_sampling() {
        orbit_max_gap_steps = std::max<step_t>(
            1,
            static_cast<step_t>(config::ORBIT_MAX_SAMPLE_GAP_SECONDS / runtime_config::time_step)
        );

        constexpr double center_reference_seconds_per_point_target =
            config::SECONDS_PER_YEAR / config::ORBIT_CENTER_REFERENCE_POINTS_PER_YEAR;
        orbit_center_reference_sample_every_steps = std::max<step_t>(
            1,
            static_cast<step_t>(center_reference_seconds_per_point_target / runtime_config::time_step)
        );

        const double center_reference_seconds_per_point =
            static_cast<double>(orbit_center_reference_sample_every_steps) * runtime_config::time_step;
        orbit_center_reference_max_points = std::max<std::size_t>(
            2,
            static_cast<std::size_t>(std::ceil(
                config::ORBIT_CENTER_REFERENCE_YEARS * config::SECONDS_PER_YEAR / center_reference_seconds_per_point
            )) + 1
        );

        // Hosts for the turning-angle sampling until the first publication refreshes them
        orbit_sampling_host = compute_hierarchy(current_point_masses()).host;

        // Seed every history with the step-0 state so all bodies' coverage starts together
        save_orbit_points();
    }

    // Replaces each planet and its modeled moons by one point mass at their GM-weighted barycenter
    // Must run after CLI parsing and before CSV/orbit initialization.
    export void apply_planet_systems_approximation() {
        for (const auto& [parent_index, moon_indices] : planetary_systems) {
            double total_gravitational_mass = celestial_bodies.original_gravitational_masses[parent_index];
            Vec3 weighted_position = celestial_bodies.position(parent_index) * celestial_bodies.original_gravitational_masses[parent_index];
            Vec3 weighted_velocity = celestial_bodies.velocity(parent_index) * celestial_bodies.original_gravitational_masses[parent_index];

            for (const std::size_t moon_index : moon_indices) {
                total_gravitational_mass += celestial_bodies.original_gravitational_masses[moon_index];
                weighted_position += celestial_bodies.position(moon_index) * celestial_bodies.original_gravitational_masses[moon_index];
                weighted_velocity += celestial_bodies.velocity(moon_index) * celestial_bodies.original_gravitational_masses[moon_index];
                celestial_bodies.enabled[moon_index] = false;
            }

            celestial_bodies.set_position(parent_index, weighted_position / total_gravitational_mass);
            celestial_bodies.set_velocity(parent_index, weighted_velocity / total_gravitational_mass);
            celestial_bodies.gravitational_masses[parent_index] = total_gravitational_mass;
        }

        accelerations_at_current_positions.reset();
    }

    // Clears both trail histories and the sampling state (restore, physical edits)
    void clear_orbit_histories() {
        for (auto& history : orbit_history) history.clear();
        for (auto& history : orbit_center_reference_history) history.clear();
        orbit_turn_since_sample.fill(0.0);
    }

    // One slot only
    void clear_orbit_history(const std::size_t i) {
        orbit_history[i].clear();
        orbit_center_reference_history[i].clear();
        orbit_turn_since_sample[i] = 0.0;
    }

    // Returns slot index or nullopt
    std::optional<std::size_t> create_body(const ui_data::CreateBodyCommand& cmd) {
        // Don't allow non-full interaction sets
        if (runtime_config::interaction_set != runtime_config::InteractionSet::full) return std::nullopt;

        // Compute absolut position & velocity (changes if reference was set)
        Vec3 position = cmd.position;
        Vec3 velocity = cmd.velocity;

        if (cmd.reference_index) {
            const std::size_t r = *cmd.reference_index;
            if (r >= NUM_CELESTIAL_BODIES || !celestial_bodies.enabled[r]) return std::nullopt;
            position += celestial_bodies.position(r);
            velocity += celestial_bodies.velocity(r);
        }

        // Finite values (zero/negative masses stay allowed, like edits)
        // Finite: position, velocity, mass, physical_radius_m
        // physical_radius_m must be >= 0
        if (!position.is_finite() || !velocity.is_finite() || !std::isfinite(cmd.mass)
            || !std::isfinite(cmd.physical_radius_m) || cmd.physical_radius_m < 0
            || is_blank(cmd.name)) {
            return std::nullopt;
        }

        const auto coincides = [&](const Vec3& p, const std::size_t self) {
            for (std::size_t k = 0; k < NUM_CELESTIAL_BODIES; ++k)
                if (k != self && celestial_bodies.enabled[k] && celestial_bodies.position(k) == p) return true;
            return false;
        };

        if (coincides(position, config::NO_BODY)) return std::nullopt;

        // Free slot for the new (custom) body
        std::optional<std::size_t> slot;

        // Custom bodies live only in the custom range: slot < NUM_CATALOG_BODIES always means "this is a catalog body"
        for (std::size_t i = NUM_CATALOG_BODIES; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) {
                slot = i;
                break;
            }
        }

        if (!slot) return std::nullopt;
        const std::size_t i = *slot;

        // Overwrite every field (the slot may contain a deleted body's leftovers)
        celestial_bodies.set_position(i, position);
        celestial_bodies.set_velocity(i, velocity);

        celestial_bodies.physical_radius_m[i] = cmd.physical_radius_m;

        celestial_bodies.enabled[i] = true;
        celestial_bodies.rendering_visible[i] = true;

        const double gravitational_mass = cmd.mass * GRAVITATIONAL_CONSTANT;
        celestial_bodies.original_gravitational_masses[i] = gravitational_mass;
        celestial_bodies.gravitational_masses[i] = gravitational_mass;

        celestial_bodies.names[i] = cmd.name;

        celestial_bodies.draw_radii_2d[i] = config::CUSTOM_BODY_RADIUS_2D;
        celestial_bodies.draw_radii_3d[i] = config::CUSTOM_BODY_RADIUS_3D;

        celestial_bodies.colors[i] = cmd.color;

        celestial_bodies.texture_ids[i] = cmd.texture_id;

        celestial_bodies.j2[i] = 0.0;
        celestial_bodies.equatorial_radii[i] = 0.0;
        celestial_bodies.pole_axes[i] = Vec3{};

        celestial_bodies.body_ids[i] = celestial_bodies.next_body_id++;

        // Slot-specific state
        clear_orbit_history(i);

        // Rebuild the pairs
        force_pairs::initialize_all_pairs(celestial_bodies);
        force_pairs::set_interaction_set(planetary_systems);

        return i;
    }

    bool delete_body(const std::size_t i) {
        // Don't allow non-full interaction sets
        if (runtime_config::interaction_set != runtime_config::InteractionSet::full) return false;

        if (i >= NUM_CELESTIAL_BODIES || !celestial_bodies.enabled[i]) return false;

        // Deleting the last body is allowed: An empty simulation can be the starting point for a custom scenario

        celestial_bodies.enabled[i] = false;
        clear_orbit_history(i);

        // Rebuild the pairs
        force_pairs::initialize_all_pairs(celestial_bodies);
        force_pairs::set_interaction_set(planetary_systems);

        return true;
    }

    export bool initialize_csv_output() {
        csv_data.clear();
        last_csv_sample_step.reset();
        live_csv_write_failed = false;
        csv_output_initialized = false;

        const bool has_path = runtime_config::csv_path.has_value();
        const bool has_cadence = runtime_config::sample_csv_data_every_steps.has_value();
        if (!has_path && !has_cadence && !runtime_config::csv_live) return true;

        if (!has_path || !has_cadence || *runtime_config::sample_csv_data_every_steps == 0) {
            std::cerr << "Error: CSV output requires a path and a positive sampling cadence.\n";
            return false;
        }

        if (runtime_config::csv_live) {
            live_csv_file.open(*runtime_config::csv_path, std::ios::out | std::ios::trunc);
            if (!live_csv_file.is_open()) {
                std::cerr << "Error: Could not open CSV file " << *runtime_config::csv_path << ".\n";
                return false;
            }

            live_csv_file.precision(std::numeric_limits<double>::max_digits10);
            write_csv_header(live_csv_file);
            if (!live_csv_file) {
                std::cerr << "Error: Failed to write CSV header to " << *runtime_config::csv_path << ".\n";
                live_csv_write_failed = true;
                live_csv_file.close();
                return false;
            }
        }

        csv_output_initialized = true;
        if (record_csv_sample(true)) return true;

        if (live_csv_file.is_open()) live_csv_file.close();
        csv_output_initialized = false;
        return false;
    }

    void update_csv_data() {
        record_csv_sample(false);
    }

    export bool finalize_csv_output() {
        if (!csv_output_initialized) return true;

        bool write_succeeded = record_csv_sample(true);

        if (runtime_config::csv_live) {
            if (live_csv_file.is_open()) {
                live_csv_file.close();
                if (!live_csv_file && !live_csv_write_failed) {
                    std::cerr << "Error: Failed to finish writing CSV data to "
                        << *runtime_config::csv_path << ".\n";
                    write_succeeded = false;
                }
            }

            csv_output_initialized = false;
            return write_succeeded && !live_csv_write_failed;
        }

        std::ofstream csv_file(*runtime_config::csv_path, std::ios::out | std::ios::trunc);
        if (!csv_file.is_open()) {
            std::cerr << "Error: Could not open CSV file " << *runtime_config::csv_path << ".\n";
            csv_output_initialized = false;
            return false;
        }

        // Preserve enough digits to reconstruct the original double values.
        csv_file.precision(std::numeric_limits<double>::max_digits10);
        write_csv_header(csv_file);
        for (const auto& entry : csv_data) {
            write_csv_entry(csv_file, entry);
        }

        csv_file.close();
        if (!csv_file) {
            std::cerr << "Error: Failed to write CSV data to " << *runtime_config::csv_path << ".\n";
            write_succeeded = false;
        }

        csv_output_initialized = false;
        return write_succeeded;
    }


    // Physical metrics (diagnostics)
    Vec3 calculate_linear_momentum() {
        Vec3 momentum_times_g{};

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            momentum_times_g += celestial_bodies.velocity(i) * celestial_bodies.gravitational_masses[i];
        }

        return momentum_times_g / GRAVITATIONAL_CONSTANT;
    }

    double calculate_kinetic_energy() {
        // Definitions:
        // µ_i = G * m_i

        // Kinetic energy:
        // K = sum_i 1/2 * m_i * |v_i|^2
        //   = 1/2 sum_i µ_i / G * |v_i|^2
        //   = 1/(2 * G) sum_i µ_i * |v_i|^2
        //   = 1/(2 * G) sum_i µ_i * (v_i dot v_i)
        // These formations improve the performance, because instead of diving by 2*G for every body, we only compute it once.

        double kinetic_energy_times_2g = 0;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            kinetic_energy_times_2g += celestial_bodies.gravitational_masses[i] * celestial_bodies.velocity(i).dot(celestial_bodies.velocity(i));
        }

        return kinetic_energy_times_2g / (GRAVITATIONAL_CONSTANT * 2);
    }

    double calculate_total_energy() {
        const double kinetic_energy = calculate_kinetic_energy();

        // Definitions:
        // µ_i = G * m_i
        // r = |r_j - r_i|, n = (r_j - r_i) / r
        // R_i = equatorial radius, k_i = unit pole axis
        // u_i = n dot k_i, P2(u) = (3*u^2 - 1) / 2

        // Newtonian potential energy:
        // U_N = -sum_(active pairs i < j) G*m_i*m_j / r
        //     = -(1/G) * sum_(active pairs i < j) µ_i*µ_j / r

        // J2 potential energy correction:
        // U_J2 = sum_(active pairs i < j)
        //          G*m_i*m_j / r^3
        //          * [J2_i*R_i^2*P2(u_i) + J2_j*R_j^2*P2(u_j)]
        //      = (1/G) * sum_(active pairs i < j)
        //          µ_i*µ_j / r
        //          * [J2_i*(R_i/r)^2*P2(u_i) + J2_j*(R_j/r)^2*P2(u_j)]

        // Combined potential energy:
        // U = (1/G) * sum_(active pairs i < j)
        //               µ_i*µ_j / r
        //               * [-1 + J2_i*(R_i/r)^2*P2(u_i) + J2_j*(R_j/r)^2*P2(u_j)]

        double potential_energy_times_g = 0;

        for (const auto& [i, j] : force_pairs::active_pairs) {
            const Vec3 separation = celestial_bodies.position(i) - celestial_bodies.position(j);
            const double distance = separation.length();

            double j2_correction = 0.0;

            if (runtime_config::use_j2) {
                const Vec3 direction = separation / distance;

                for (const std::size_t source : {i, j}) {
                    if (celestial_bodies.j2[source] == 0.0 || celestial_bodies.gravitational_masses[source] == 0.0) {
                        continue;
                    }

                    const double u = direction.dot(celestial_bodies.pole_axes[source]);
                    const double p2 = 0.5 * (3.0 * u * u - 1.0);
                    const double radius_ratio = celestial_bodies.equatorial_radii[source] / distance;

                    j2_correction += celestial_bodies.j2[source] * radius_ratio * radius_ratio * p2;
                }
            }

            potential_energy_times_g += celestial_bodies.gravitational_masses[i] * celestial_bodies.gravitational_masses[j] / distance * (-1.0 + j2_correction);
        }

        const double potential_energy = potential_energy_times_g / GRAVITATIONAL_CONSTANT;

        return kinetic_energy + potential_energy;
    }

    double calculate_total_mass() {
        double total_gravitation_masses = 0;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            total_gravitation_masses += celestial_bodies.gravitational_masses[i];
        }

        return total_gravitation_masses / GRAVITATIONAL_CONSTANT;
    }

    Vec3 calculate_barycenter(const double total_mass) {
        // Barycenter:
        // R = (sum_i m_i * r_i) / (sum_i m_i)
        //   = (sum_i µ_i / G * r_i) / (sum_i m_i * G / G)
        //   = (sum_i µ_i * r_i) / (sum_i m_i * G)

        Vec3 weighted_positions{};

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            weighted_positions += celestial_bodies.position(i) * celestial_bodies.gravitational_masses[i];
        }

        return weighted_positions / (total_mass * GRAVITATIONAL_CONSTANT);
    }

    Vec3 calculate_expected_barycenter(const Vec3& baseline_barycenter, const Vec3& initial_linear_momentum, const double total_mass, const step_t baseline_steps_simulated) {
        const double elapsed_seconds = (static_cast<double>(config::steps_simulated.load()) - static_cast<double>(baseline_steps_simulated)) * runtime_config::time_step;
        return baseline_barycenter + initial_linear_momentum / total_mass * elapsed_seconds;
    }

    export void reset_diagnostics_baseline() {
        const double total_mass = calculate_total_mass();
        diagnostics_baseline = {
            .total_energy    = calculate_total_energy(),
            .linear_momentum = calculate_linear_momentum(),
            .barycenter      = std::isfinite(total_mass) && total_mass != 0.0 ? calculate_barycenter(total_mass) : Vec3{},
            .steps_simulated = config::steps_simulated.load()
        };
    }


    // J2 contributions of pair (i, j); Direction points from i to j
    void add_j2_pair_accelerations(Accelerations& a, const std::size_t i, const std::size_t j, const Vec3& first_to_second_direction, const double distance) {
        const auto& bodies = simulation::celestial_bodies;

        // The direct J2 acceleration acts on the target
        // Its reaction on the oblate source is scaled by target_mass/source_mass, equivalently
        // target_GM/source_GM, so total linear momentum remains conserved
        if (bodies.j2[j] != 0.0 && bodies.gravitational_masses[j] != 0.0) {
            const Vec3 j2_on_first = bodies.j2_acceleration_at(
                j,
                first_to_second_direction * -1.0,
                distance
            );
            a.x[i] += j2_on_first.x;
            a.y[i] += j2_on_first.y;
            a.z[i] += j2_on_first.z;

            a.x[j] -= j2_on_first.x * (bodies.gravitational_masses[i] / bodies.gravitational_masses[j]);
            a.y[j] -= j2_on_first.y * (bodies.gravitational_masses[i] / bodies.gravitational_masses[j]);
            a.z[j] -= j2_on_first.z * (bodies.gravitational_masses[i] / bodies.gravitational_masses[j]);
        }

        if (bodies.j2[i] != 0.0 && bodies.gravitational_masses[i] != 0.0) {
            const Vec3 j2_on_second = bodies.j2_acceleration_at(
                i,
                first_to_second_direction,
                distance
            );
            a.x[j] += j2_on_second.x;
            a.y[j] += j2_on_second.y;
            a.z[j] += j2_on_second.z;

            a.x[i] -= j2_on_second.x * (bodies.gravitational_masses[j] / bodies.gravitational_masses[i]);
            a.y[i] -= j2_on_second.y * (bodies.gravitational_masses[j] / bodies.gravitational_masses[i]);
            a.z[i] -= j2_on_second.z * (bodies.gravitational_masses[j] / bodies.gravitational_masses[i]);
        }
    }

    Accelerations compute_accelerations() {
        force_pairs::record_acceleration_evaluation();

#if SIMD_PLATFORM_SUPPORTED
        if (runtime_config::use_simd) {
            PackedBodies p;
            p.pack_enabled_bodies(celestial_bodies);
#if SIMULATION_HAS_NEON_SIMD
            const Accelerations packed = compute_accelerations_full_neon(p);
#elif SIMULATION_HAS_WASM_SIMD
            const Accelerations packed = compute_accelerations_full_wasm(p);
#else
# error SIMD not supported (should be unreachable; Check the SIMD_PLATFORM_SUPPORTED macro).
#endif

            Accelerations a{};
            for (std::size_t k = 0; k < p.count; ++k) {
                const std::size_t s = p.slot[k];
                a.x[s] = packed.x[k];
                a.y[s] = packed.y[k];
                a.z[s] = packed.z[k];
            }

            if (runtime_config::use_j2) {
                for (const auto& [i, j] : force_pairs::active_pairs) {
                    if (celestial_bodies.j2[i] == 0.0 && celestial_bodies.j2[j] == 0.0) continue;
                    const Vec3 separation{
                        celestial_bodies.pos_x[j] - celestial_bodies.pos_x[i],
                        celestial_bodies.pos_y[j] - celestial_bodies.pos_y[i],
                        celestial_bodies.pos_z[j] - celestial_bodies.pos_z[i]
                    };
                    const double distance = separation.length();
                    add_j2_pair_accelerations(a, i, j, separation / distance, distance);
                }
            }

            return a;
        }
#endif

        Accelerations accelerations = {};

        for (const auto& [i, j] : force_pairs::active_pairs) {
            const Vec3 separation{
                celestial_bodies.pos_x[j] - celestial_bodies.pos_x[i],
                celestial_bodies.pos_y[j] - celestial_bodies.pos_y[i],
                celestial_bodies.pos_z[j] - celestial_bodies.pos_z[i]
            };
            const double distance = separation.length();
            const Vec3 first_to_second_direction = separation / distance;

            // Do not risk any rounding changes by moving the scope; Leave the variable here
            // ReSharper disable once CppTooWideScope
            const double distance_squared = distance * distance;

            // Evaluate each Newtonian pair once
            // These accelerations correspond to equal-and-opposite forces because mass is proportional to GM
            {
#ifdef REPRODUCE_RQ1_ROUNDING
                // Before 2f62c06, Vec3 multiplication rounded before accumulation
#pragma clang fp contract(off)
#endif
                accelerations.x[i] += first_to_second_direction.x * (celestial_bodies.gravitational_masses[j] / distance_squared);
                accelerations.y[i] += first_to_second_direction.y * (celestial_bodies.gravitational_masses[j] / distance_squared);
                accelerations.z[i] += first_to_second_direction.z * (celestial_bodies.gravitational_masses[j] / distance_squared);

                accelerations.x[j] -= first_to_second_direction.x * (celestial_bodies.gravitational_masses[i] / distance_squared);
                accelerations.y[j] -= first_to_second_direction.y * (celestial_bodies.gravitational_masses[i] / distance_squared);
                accelerations.z[j] -= first_to_second_direction.z * (celestial_bodies.gravitational_masses[i] / distance_squared);
            }

            if (runtime_config::use_j2) {
                add_j2_pair_accelerations(accelerations, i, j, first_to_second_direction, distance);
            }
        }

        return accelerations;
    }

    // Graphs
    export GraphSample make_graph_sample() {
        GraphSample sample;
        sample.step = config::steps_simulated.load();

        if (!accelerations_at_current_positions) {
            // The next simulate_step reuses this cache, so this costs no extra force evaluation
            accelerations_at_current_positions = compute_accelerations();
        }

        const auto& accelerations = *accelerations_at_current_positions;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (celestial_bodies.enabled[i]) {
                sample.body_id[i] = celestial_bodies.body_ids[i]; // enabled

                sample.position[i] = celestial_bodies.position(i);
                sample.velocity[i] = celestial_bodies.velocity(i);
                sample.mass[i] = celestial_bodies.gravitational_masses[i] / GRAVITATIONAL_CONSTANT;
                sample.acceleration[i] = {accelerations.x[i], accelerations.y[i], accelerations.z[i]};
            } else {
                sample.body_id[i] = config::NO_BODY_ID; // disabled

                // Disabled bodies keep NaN values
                constexpr double NaN = std::numeric_limits<double>::quiet_NaN();
                sample.position[i] = sample.velocity[i] = sample.acceleration[i] = {NaN, NaN, NaN};
                sample.mass[i] = NaN;
            }
        }

        sample.energy = calculate_total_energy();
        sample.energy_drift = sample.energy - diagnostics_baseline.total_energy;
        sample.kinetic_energy = calculate_kinetic_energy();

        sample.momentum = calculate_linear_momentum();
        sample.momentum_drift = sample.momentum - diagnostics_baseline.linear_momentum;

        const double total_mass = calculate_total_mass();

        if (std::isfinite(total_mass) && total_mass != 0.0) {
            const Vec3 barycenter = calculate_barycenter(total_mass);
            const Vec3 expected = calculate_expected_barycenter(
                diagnostics_baseline.barycenter,
                diagnostics_baseline.linear_momentum,
                total_mass,
                diagnostics_baseline.steps_simulated
            );

            sample.barycenter_drift = barycenter - expected;
            sample.barycenter_valid = std::isfinite(sample.barycenter_drift.x)
                                      && std::isfinite(sample.barycenter_drift.y)
                                      && std::isfinite(sample.barycenter_drift.z);
        }

        sample.hierarchy = compute_hierarchy(current_point_masses());

        return sample;
    }


    export void simulate_step() {
#ifdef REPRODUCE_RQ1_ROUNDING
        // Preserve the separate multiply and add roundings of the original Vec3 updates
#pragma clang fp contract(off)
#endif
        if (!accelerations_at_current_positions.has_value()) {
            accelerations_at_current_positions = compute_accelerations();
        }

        const auto& [acc_x, acc_y, acc_z] = *accelerations_at_current_positions;

        // Velocity Verlet: keep the orbit phase stable over many short-period inner-planet revolutions
        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            celestial_bodies.pos_x[i] += celestial_bodies.vel_x[i] * runtime_config::time_step + acc_x[i] * runtime_config::half_dt_squared;
            celestial_bodies.pos_y[i] += celestial_bodies.vel_y[i] * runtime_config::time_step + acc_y[i] * runtime_config::half_dt_squared;
            celestial_bodies.pos_z[i] += celestial_bodies.vel_z[i] * runtime_config::time_step + acc_z[i] * runtime_config::half_dt_squared;
        }

        const Accelerations next_accelerations = compute_accelerations();

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            celestial_bodies.vel_x[i] += (acc_x[i] + next_accelerations.x[i]) * runtime_config::half_dt;
            celestial_bodies.vel_y[i] += (acc_y[i] + next_accelerations.y[i]) * runtime_config::half_dt;
            celestial_bodies.vel_z[i] += (acc_z[i] + next_accelerations.z[i]) * runtime_config::half_dt;
        }

        // accelerations_at_current_positions now correspond to next_accelerations
        accelerations_at_current_positions = next_accelerations;

        ++config::steps_simulated;
        save_orbit_points();
        update_csv_data();

        if (!runtime_config::headless && graph_history.due(config::steps_simulated)) {
            graph_history.record(make_graph_sample());
        }
    }

    export std::shared_ptr<const ui_data::RenderSnapshot> latest_snapshot() {
        std::lock_guard lock(snapshot_lock);
        return published_snapshot;
    }

    // Builds a render snapshot from the simulation-owned state (no lock needed: the simulation thread is the only owner
    // of celestial_bodies and both orbit histories) and publishes it atomically
    export void publish_snapshot() {
        auto snap = std::make_shared<ui_data::RenderSnapshot>();

        const std::uint64_t center_id = config::center_body_id.load();
        std::size_t center_index = config::NO_BODY;

        if (center_id != config::NO_BODY_ID) {
            for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
                if (celestial_bodies.enabled[i] && celestial_bodies.body_ids[i] == center_id) {
                    center_index = i;
                    break;
                }
            }

            if (center_index == config::NO_BODY) {
                // Body is gone (delete/restore/import); keep a newer renderer choice
                std::uint64_t expected = center_id;
                config::center_body_id.compare_exchange_strong(expected, config::NO_BODY_ID);
            }
        }

        snap->center_index = center_index;
        const bool has_center_body = center_index != config::NO_BODY;

        snap->step = config::steps_simulated.load();

        static std::uint64_t next_publication = 1;
        snap->publication = next_publication++;

        // Computed first: the trails below decide by it which center history they may use
        snap->hierarchy = compute_hierarchy(current_point_masses());
        orbit_sampling_host = snap->hierarchy.host;

        const Vec3 center = has_center_body ? celestial_bodies.position(snap->center_index) : Vec3{0, 0, 0};
        std::size_t max_used = 0;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            const Vec3 absolute_pos = celestial_bodies.position(i);
            const Vec3 relative_pos = absolute_pos - center;
            snap->bodies[i] = {
                .id                      = celestial_bodies.body_ids[i],
                .name                    = celestial_bodies.names[i],
                .relative_position       = relative_pos,
                .absolute_position       = absolute_pos,
                .velocity                = celestial_bodies.velocity(i),
                .mass                    = celestial_bodies.get_mass(i),
                .physical_radius_m       = celestial_bodies.physical_radius_m[i],
                .radius_2d               = celestial_bodies.draw_radii_2d[i],
                .radius_3d               = celestial_bodies.draw_radii_3d[i],
                .color                   = celestial_bodies.colors[i],
                .texture_id              = celestial_bodies.texture_ids[i],
                .rendering_visible       = celestial_bodies.rendering_visible[i],
                .gravitational_parameter = celestial_bodies.gravitational_masses[i],
                .j2                      = celestial_bodies.j2[i],
                .j2_reference_radius_m   = celestial_bodies.equatorial_radii[i],
                .pole_axis               = celestial_bodies.pole_axes[i],
            };

            const auto& history = orbit_history[i];
            max_used = std::max(max_used, history.size());

            // Don't include center in snapshot
            if (i == snap->center_index) continue;
            if (history.size() < 2) continue;

            snap->orbits[i].color = celestial_bodies.colors[i];

            auto& points = snap->orbits[i].points;
            const Vec3 body_now = celestial_bodies.position(i);

            if (!has_center_body) {
                points.reserve(history.size() + 1);
                for (const OrbitSample& sample : history) points.push_back(sample.position);
                points.push_back(body_now);
                continue;
            }

            const auto& center_history = orbit_history[snap->center_index];
            const auto& center_reference_history = orbit_center_reference_history[snap->center_index];

            // Bodies in the same planet-level system (planet + moons, siblings) need the center's high-resolution
            // history. Distant bodies may fall back to the coarse, centuries-long center history: its interpolation
            // error is invisible at planetary distances and allows complete outer orbits
            const bool allow_coarse = !share_local_system(snap->hierarchy, snap->center_index, i);
            const step_t fine_start = center_history.empty() ? snap->step : center_history.front().step;

            HistoryCursor body_at(history, snap->step, body_now);
            HistoryCursor center_fine_at(center_history, snap->step, center);
            // The coarse history only covers the past and ends at its newest sample
            HistoryCursor center_coarse_at(
                center_reference_history,
                center_reference_history.empty() ? 0 : center_reference_history.back().step,
                center_reference_history.empty() ? Vec3{} : center_reference_history.back().position
            );

            auto emit = [&](const step_t step) {
                const std::optional<Vec3> c = step >= fine_start
                                                  ? center_fine_at.at(step)
                                                  : allow_coarse
                                                  ? center_coarse_at.at(step)
                                                  : std::nullopt;
                if (!c) return; // outside the center's coverage

                if (const std::optional<Vec3> body = body_at.at(step)) points.push_back(*body - *c);
            };

            // The relative path contains the center's motion too: besides the body's own samples, emit points at
            // the center's samples in between (body interpolated linearly), or a slowly sampled body's trail in a
            // fast-moving frame becomes polygonal (ex. the Sun or Neptune with Earth as origin)
            // Steps stay increasing, as the cursors require
            StepWalker center_fine_steps(center_history);
            StepWalker center_coarse_steps(center_reference_history);
            points.reserve(history.size() + center_history.size() + 1);

            for (std::size_t j = 0; j < history.size(); j++) {
                const step_t lo = history[j].step;
                const step_t hi = j + 1 < history.size() ? history[j + 1].step : snap->step;

                emit(lo);
                if (allow_coarse && lo < fine_start) {
                    center_coarse_steps.for_each_between(lo, std::min(hi, fine_start), emit);
                }
                center_fine_steps.for_each_between(lo, hi, emit);
            }

            // Connect the trail head to the body's current position
            if (history.back().step != snap->step) points.push_back(body_now - center);
        }

        snap->max_orbit_points_used = max_used;

        snap->checkpoints.reserve(checkpoints.size());

        for (const auto& checkpoint : checkpoints) {
            const double simulated_seconds = static_cast<double>(checkpoint.steps_simulated) * checkpoint.time_step;

            snap->checkpoints.push_back({.id = checkpoint.id, .simulated_seconds = simulated_seconds, .label = checkpoint.label});
        }

        snap->linear_momentum = calculate_linear_momentum();
        snap->baseline_linear_momentum = diagnostics_baseline.linear_momentum;
        snap->momentum_drift = snap->linear_momentum - diagnostics_baseline.linear_momentum;

        snap->total_energy = calculate_total_energy();
        snap->baseline_energy = diagnostics_baseline.total_energy;
        snap->energy_drift = snap->total_energy - diagnostics_baseline.total_energy;

        const double total_mass = calculate_total_mass();

        if (std::isfinite(total_mass) && total_mass != 0.0) {
            snap->barycenter = calculate_barycenter(total_mass);
            snap->expected_barycenter = calculate_expected_barycenter(
                diagnostics_baseline.barycenter,
                snap->baseline_linear_momentum,
                total_mass,
                diagnostics_baseline.steps_simulated
            );

            snap->barycenter_drift = snap->barycenter - snap->expected_barycenter;
            snap->barycenter_valid = snap->barycenter.is_finite() && snap->expected_barycenter.is_finite() && snap->barycenter_drift.is_finite();
        }

        {
            std::lock_guard lock(snapshot_lock);
            published_snapshot = std::move(snap);
        }
    }

    // Checkpoints
    export void save_checkpoint() {
        // TODO: Add "Include trail history” checkbox when saving

        auto& state = checkpoints.emplace_back();

        state.id = next_checkpoint_id++;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            state.px[i] = celestial_bodies.pos_x[i];
            state.py[i] = celestial_bodies.pos_y[i];
            state.pz[i] = celestial_bodies.pos_z[i];

            state.vx[i] = celestial_bodies.vel_x[i];
            state.vy[i] = celestial_bodies.vel_y[i];
            state.vz[i] = celestial_bodies.vel_z[i];

            state.physical_radius_m[i] = celestial_bodies.physical_radius_m[i];
            state.enabled[i] = celestial_bodies.enabled[i];
            state.rendering_visible[i] = celestial_bodies.rendering_visible[i];

            state.gravitational_masses[i] = celestial_bodies.gravitational_masses[i];
            state.original_gravitational_masses[i] = celestial_bodies.original_gravitational_masses[i];
            state.names[i] = celestial_bodies.names[i];

            state.draw_radii_2d[i] = celestial_bodies.draw_radii_2d[i];
            state.draw_radii_3d[i] = celestial_bodies.draw_radii_3d[i];
            state.colors[i] = celestial_bodies.colors[i];

            state.texture_ids[i] = celestial_bodies.texture_ids[i];

            state.j2[i] = celestial_bodies.j2[i];
            state.equatorial_radii[i] = celestial_bodies.equatorial_radii[i];
            state.pole_axes[i] = celestial_bodies.pole_axes[i];

            state.body_ids[i] = celestial_bodies.body_ids[i];
        }

        state.steps_simulated = config::steps_simulated;
        state.time_step = runtime_config::time_step;
        state.run_time_seconds = config::timer.seconds();

        state.body_set = runtime_config::body_set;
        state.interaction_set = runtime_config::interaction_set;
        state.use_j2 = runtime_config::use_j2;
        state.use_simd = runtime_config::use_simd;

        state.label = std::format(
            "{}",
            state.id == 0 ? "Initial state" : std::format("Checkpoint {}", state.id) // "Initial state" / "Checkpoint [id]"
        );
    }

    bool delete_checkpoint(const std::uint64_t id) {
        // Preserve the initial scenario for Reset simulation
        if (id == 0) return false;

        const auto it = std::ranges::find(checkpoints, id, &SimulationCheckpoint::id);

        if (it == checkpoints.end()) return false;

        checkpoints.erase(it);
        return true;
    }

    bool load_checkpoint(const std::uint64_t id) {
        const auto it = std::ranges::find(checkpoints, id, &SimulationCheckpoint::id);

        if (it == checkpoints.end()) return false;

        const auto& checkpoint = *it;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            celestial_bodies.pos_x[i] = checkpoint.px[i];
            celestial_bodies.pos_y[i] = checkpoint.py[i];
            celestial_bodies.pos_z[i] = checkpoint.pz[i];

            celestial_bodies.vel_x[i] = checkpoint.vx[i];
            celestial_bodies.vel_y[i] = checkpoint.vy[i];
            celestial_bodies.vel_z[i] = checkpoint.vz[i];

            celestial_bodies.physical_radius_m[i] = checkpoint.physical_radius_m[i];
            celestial_bodies.enabled[i] = checkpoint.enabled[i];
            celestial_bodies.rendering_visible[i] = checkpoint.rendering_visible[i];

            celestial_bodies.gravitational_masses[i] = checkpoint.gravitational_masses[i];
            celestial_bodies.original_gravitational_masses[i] = checkpoint.original_gravitational_masses[i];
            celestial_bodies.names[i] = checkpoint.names[i];

            celestial_bodies.draw_radii_2d[i] = checkpoint.draw_radii_2d[i];
            celestial_bodies.draw_radii_3d[i] = checkpoint.draw_radii_3d[i];
            celestial_bodies.colors[i] = checkpoint.colors[i];

            celestial_bodies.texture_ids[i] = checkpoint.texture_ids[i];

            celestial_bodies.j2[i] = checkpoint.j2[i];
            celestial_bodies.equatorial_radii[i] = checkpoint.equatorial_radii[i];
            celestial_bodies.pole_axes[i] = checkpoint.pole_axes[i];

            celestial_bodies.body_ids[i] = checkpoint.body_ids[i];
        }

        config::steps_simulated = checkpoint.steps_simulated;
        // TODO Make these changeable in the UI (-> then restoring here is actually needed)
        // runtime_config::time_step = checkpoint.time_step;
        // runtime_config::half_dt = 0.5 * checkpoint.time_step;
        // runtime_config::half_dt_squared = 0.5 * checkpoint.time_step * checkpoint.time_step;

        // runtime_config::body_set = checkpoint.body_set;
        // runtime_config::interaction_set = checkpoint.interaction_set;
        // runtime_config::use_j2 = checkpoint.use_j2;
        // runtime_config::use_simd = checkpoint.use_simd;

        accelerations_at_current_positions.reset(); // Reset stale accelerations

        clear_orbit_histories();

        // Rebuild the pairs
        force_pairs::initialize_all_pairs(celestial_bodies);
        force_pairs::set_interaction_set(planetary_systems);

        config::timer.pause();
        config::timer.set_seconds(checkpoint.run_time_seconds);
        return true;
    }

    // Builds a checkpoint from an imported state (catalog defaults from checkpoint 0) and restores it
    // Returns the new checkpoint's ID, or nullopt (SIMD / pruned interaction set / no checkpoint 0)
    std::optional<std::uint64_t> import_state(const ui_data::ImportStateCommand& cmd) {
        // Don't allow non-full interaction sets
        if (runtime_config::interaction_set != runtime_config::InteractionSet::full) return std::nullopt;

        const auto initial = std::ranges::find(checkpoints, 0, &SimulationCheckpoint::id);
        if (initial == checkpoints.end()) return std::nullopt;

        SimulationCheckpoint state = *initial; // Catalog defaults for every catalog slot (names, colors, radii, J2, textures)
        state.id = next_checkpoint_id++;
        state.label = cmd.label;
        std::ranges::fill(state.enabled, false); // Bodies not in the file stay disabled

        std::size_t next_custom_slot = NUM_CATALOG_BODIES; // The parser allows at most MAX_CUSTOM_BODIES

        for (const auto& body : cmd.bodies) {
            const bool catalog = body.catalog_index.has_value();
            const std::size_t i = catalog ? *body.catalog_index : next_custom_slot++;

            state.enabled[i] = true;
            state.rendering_visible[i] = body.visible;
            state.body_ids[i] = catalog ? i : celestial_bodies.next_body_id++; // Custom: fresh ID, never reused
            state.names[i] = body.name;

            state.px[i] = body.position.x;
            state.py[i] = body.position.y;
            state.pz[i] = body.position.z;
            state.vx[i] = body.velocity.x;
            state.vy[i] = body.velocity.y;
            state.vz[i] = body.velocity.z;

            state.gravitational_masses[i] = body.gravitational_parameter;
            state.original_gravitational_masses[i] = body.gravitational_parameter; // Only used for planet-systems aggregation at startup

            if (!catalog) {
                // Custom defaults: the template slot holds whatever was there at startup
                state.physical_radius_m[i] = 0.0;
                state.draw_radii_2d[i] = config::CUSTOM_BODY_RADIUS_2D;
                state.draw_radii_3d[i] = config::CUSTOM_BODY_RADIUS_3D;
                state.colors[i] = config::CUSTOM_BODY_DEFAULT_COLOR;
                state.texture_ids[i].reset();
                state.j2[i] = 0.0;
                state.equatorial_radii[i] = 0.0;
                state.pole_axes[i] = Vec3{};
            }

            if (body.texture_id) state.texture_ids[i] = *body.texture_id; // Inner std::nullopt = no texture

            // Key present in the file: overrides the catalog/custom default
            if (body.radius_m) state.physical_radius_m[i] = *body.radius_m;

            if (body.oblateness) {
                const auto& o = *body.oblateness; // nullopt here = explicit null = no oblateness
                state.j2[i] = o ? o->j2 : 0.0;
                state.equatorial_radii[i] = o ? o->reference_radius_m : 0.0;
                state.pole_axes[i] = o ? o->pole : Vec3{};
            }

            if (body.color) {
                state.colors[i] = body.color->value_or(catalog ? initial->colors[i] : config::CUSTOM_BODY_DEFAULT_COLOR);
            }
        }

        state.steps_simulated = cmd.steps_simulated;
        state.run_time_seconds = 0.0;

        checkpoints.push_back(std::move(state));
        const std::size_t id = checkpoints.back().id;

        if (!load_checkpoint(id)) return std::nullopt;

        return id;
    }

    bool rename_checkpoint(const std::uint64_t id, const str& new_label) {
        // Preserve the initial scenario for Reset simulation
        if (id == 0) return false;

        const bool valid = str_view(new_label).find_first_not_of(" \t\r\n") != str_view::npos;
        if (!valid) return false;

        const auto it = std::ranges::find(checkpoints, id, &SimulationCheckpoint::id);

        if (it == checkpoints.end()) return false;

        auto& checkpoint = *it;

        checkpoint.label = new_label;

        return true;
    }

    export void print_final_state() {
        const double seconds = config::timer.seconds();

        std::cout << std::format("Simulated years per second: {:.9f}\n", seconds > 0.0 ? ui_helpers::simulated_years() / seconds : 0);
        std::cout << std::format("Computation time: {:.9f} seconds\n", seconds);
        std::cout << std::format("Simulation time: {:.9f} years (@ 365 days)\n", ui_helpers::simulated_years());

        std::cout << std::format("Interaction set: {}\n", runtime_config::interaction_set_name());
        std::cout << std::format("Active force pairs: {}\n", force_pairs::active_pair_count());
        std::cout << std::format("Skipped force pairs: {}\n", force_pairs::skipped_pair_count());
        std::cout << std::format("SIMD: {}\n", runtime_config::use_simd);
        if (runtime_config::use_simd) {
#if SIMULATION_HAS_NEON_SIMD
            std::cout << "SIMD Kernel: NEON\n";
#elif SIMULATION_HAS_WASM_SIMD
            std::cout << "SIMD Kernel: WASM\n";
#else
            std::cout << "SIMD Kernel: Unknown\n";
#endif
        }

        std::cout << std::format("Acceleration evaluations: {}\n", force_pairs::acceleration_evaluation_count());
        std::cout << std::format("Newtonian pair evaluations: {}\n", force_pairs::pair_evaluation_count());

        std::cout << std::format("Steps simulated: {}\n", config::steps_simulated.load());
        std::cout << std::format("Time step: {} seconds\n", runtime_config::time_step);
        std::cout << std::format("Body set: {}\n", runtime_config::body_set_name());
        std::cout << std::format("Invocation command: {}\n", runtime_config::invocation_command);

        std::cout << "Enabled body indices: ";
        bool first_enabled_body = true;
        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;
            if (!first_enabled_body) std::cout << ',';
            std::cout << i;
            first_enabled_body = false;
        }
        std::cout << '\n';

        for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
            std::cout << celestial_bodies.position(i).to_exact_string();
            if (i != NUM_CATALOG_BODIES - 1) {
                std::cout << '|';
            }
        }
        std::cout << '\n';
    }
}

namespace {
    struct CommandBatch {
        bool bodies_changed = false;
        bool physical_edit = false;
        bool position_jump = false; // Only teleports break trails; mass/velocity/create/delete keep continuous history
        bool restored_checkpoint = false;
        bool checkpoints_changed = false;
        bool clear_graphs = false;
        std::optional<step_t> requested_steps;
        bool stop = false; // StepN: stop processing further commands in this batch

        void apply(const ui_data::UpdateBodyCommand& cmd) {
            const auto valid = [](const std::optional<double>& value) {
                return !value || std::isfinite(*value);
            };

            if (cmd.i >= NUM_CELESTIAL_BODIES) return;
            if (!simulation::celestial_bodies.enabled[cmd.i]) return;
            if (simulation::celestial_bodies.body_ids[cmd.i] != cmd.body_id) return;

            if (cmd.reference_index) {
                if (*cmd.reference_index >= NUM_CELESTIAL_BODIES || *cmd.reference_index == cmd.i || !simulation::celestial_bodies.enabled[*cmd.reference_index]) {
                    return;
                }
            }

            ui_data::UpdateBodyCommand absolute = cmd;

            if (cmd.reference_index) {
                const Vec3 position = simulation::celestial_bodies.position(*cmd.reference_index);
                const Vec3 velocity = simulation::celestial_bodies.velocity(*cmd.reference_index);

                if (absolute.px) *absolute.px += position.x;
                if (absolute.py) *absolute.py += position.y;
                if (absolute.pz) *absolute.pz += position.z;

                if (absolute.vx) *absolute.vx += velocity.x;
                if (absolute.vy) *absolute.vy += velocity.y;
                if (absolute.vz) *absolute.vz += velocity.z;
            }


            if (!valid(absolute.mass) ||
                !valid(absolute.px) || !valid(absolute.py) || !valid(absolute.pz) ||
                !valid(absolute.vx) || !valid(absolute.vy) || !valid(absolute.vz) ||
                !valid(cmd.physical_radius_m) || (cmd.physical_radius_m && *cmd.physical_radius_m < 0.0) ||
                (cmd.name && is_blank(*cmd.name))) {
                return;
            }

            bodies_changed = true;
            position_jump |= cmd.px || cmd.py || cmd.pz;
            physical_edit |= cmd.mass || cmd.px || cmd.py || cmd.pz || cmd.vx || cmd.vy || cmd.vz;

            if (cmd.mass) simulation::celestial_bodies.gravitational_masses[cmd.i] = *cmd.mass * GRAVITATIONAL_CONSTANT;
            if (absolute.px) simulation::celestial_bodies.pos_x[cmd.i] = *absolute.px;
            if (absolute.py) simulation::celestial_bodies.pos_y[cmd.i] = *absolute.py;
            if (absolute.pz) simulation::celestial_bodies.pos_z[cmd.i] = *absolute.pz;
            if (absolute.vx) simulation::celestial_bodies.vel_x[cmd.i] = *absolute.vx;
            if (absolute.vy) simulation::celestial_bodies.vel_y[cmd.i] = *absolute.vy;
            if (absolute.vz) simulation::celestial_bodies.vel_z[cmd.i] = *absolute.vz;
            if (cmd.disable_rendering) simulation::celestial_bodies.rendering_visible[cmd.i] = false;
            if (cmd.enable_rendering) simulation::celestial_bodies.rendering_visible[cmd.i] = true;
            if (cmd.name) simulation::celestial_bodies.names[cmd.i] = *cmd.name;
            if (cmd.physical_radius_m) simulation::celestial_bodies.physical_radius_m[cmd.i] = *cmd.physical_radius_m;
            if (cmd.color) simulation::celestial_bodies.colors[cmd.i] = *cmd.color;
            if (cmd.clear_texture) simulation::celestial_bodies.texture_ids[cmd.i].reset();
            else if (cmd.texture_id) simulation::celestial_bodies.texture_ids[cmd.i] = cmd.texture_id;
        }

        void apply(const ui_data::CircularizeCommand& cmd) {
            auto& bodies = simulation::celestial_bodies;

            if (cmd.i >= NUM_CELESTIAL_BODIES || cmd.reference_index >= NUM_CELESTIAL_BODIES || cmd.i == cmd.reference_index) return;
            if (!bodies.enabled[cmd.i] || !bodies.enabled[cmd.reference_index]) return;

            const auto point_masses = simulation::current_point_masses();

            // Body alone, or its system barycenter (moons then get the same Δv, so their orbits around it stay unchanged)
            PointMass self = *point_masses[cmd.i];
            std::vector<std::size_t> members;

            if (cmd.include_moons) {
                const Hierarchy h = compute_hierarchy(point_masses);
                if (can_merge(h, cmd.i, cmd.reference_index)) {
                    members = members_of(h, cmd.i);
                    self = system_barycenter(point_masses, h, cmd.i);
                }
            }

            const PointMass& ref = *point_masses[cmd.reference_index];
            const Vec3 r_rel = self.position - ref.position;
            const Vec3 v_rel = self.velocity - ref.velocity;
            const double mu = GRAVITATIONAL_CONSTANT * (self.mass + ref.mass);

            const CircularOrbit c = circular_orbit_velocity(r_rel, mu, orbit_pole(r_rel, v_rel));
            if (c.issue != CircularOrbitIssue::none) return;

            const Vec3 dv = c.velocity - v_rel;
            if (!std::isfinite(dv.length())) return;

            members.push_back(cmd.i);
            for (const std::size_t k : members) {
                bodies.vel_x[k] += dv.x;
                bodies.vel_y[k] += dv.y;
                bodies.vel_z[k] += dv.z;
            }

            bodies_changed = true;
            physical_edit = true; // No position_jump: Trails stay (like any velocity edit)
        }

        void apply(const ui_data::CaptureCheckpoint&) {
            checkpoints_changed = true;
            simulation::save_checkpoint();
        }

        void apply(const ui_data::RestoreCheckpoint& cmd) {
            if (simulation::load_checkpoint(cmd.id)) {
                checkpoints_changed = true;
                restored_checkpoint = true;
            }
        }

        void apply(const ui_data::ImportStateCommand& cmd) {
            if (simulation::import_state(cmd)) {
                checkpoints_changed = true;
                restored_checkpoint = true; // Same follow-up as a restore: baselines, graph history, pause, publish
            }
        }

        void apply(const ui_data::DeleteCheckpoint& cmd) {
            checkpoints_changed |= simulation::delete_checkpoint(cmd.id);
        }

        void apply(const ui_data::RenameCheckpoint& cmd) {
            checkpoints_changed |= simulation::rename_checkpoint(cmd.id, cmd.new_label);
        }


        void apply(const ui_data::StepN& cmd) {
            if (!config::timer.is_running() && cmd.n > 0) {
                requested_steps = cmd.n;
            } else {
                set_step_progress({});
            }

            // Because the queue is FIFO, after processing a step command (which happens here), we stop processing
            // all other commands until the step happened
            stop = true;
        }

        void apply(const ui_data::ClearGraphs&) {
            clear_graphs = true;
        }

        void apply(const ui_data::CreateBodyCommand& cmd) {
            if (simulation::create_body(cmd)) {
                bodies_changed = true;
                physical_edit = true;
            }
        }

        void apply(const ui_data::DeleteBodyCommand& cmd) {
            if (cmd.i >= NUM_CELESTIAL_BODIES) return;
            if (!simulation::celestial_bodies.enabled[cmd.i]) return;
            if (simulation::celestial_bodies.body_ids[cmd.i] != cmd.body_id) return;

            if (simulation::delete_body(cmd.i)) {
                bodies_changed = true;
                physical_edit = true;
            }
        }
    };
}

namespace simulation {
    export void simulate_cpu(const std::stop_token& stop_token) {
        auto last_publish = std::chrono::steady_clock::now();
        double last_budget_seconds = config::timer.seconds(); // Only advances while running
        double step_budget = 0.0;
        step_t since_check = 0;

        auto publish_if_due = [&] {
            const auto now = std::chrono::steady_clock::now();
            // publish at 1.2x the target FPS (smoother)
            if (now - last_publish >= std::chrono::duration<double>(1.0 / (config::TARGET_FPS * 1.2))) {
                publish_snapshot();
                last_publish = now;
            }
        };

        while (!stop_token.stop_requested()) {
            // If the **animation** appears laggy / slow, try lowering this
            // It does not affect CPU simulation speed
            constexpr step_t MAX_STEPS_PER_BATCH = 4096;
            constexpr double MAX_CATCH_UP_SECONDS = 0.25;

            CommandBatch batch;

            while (!batch.stop) {
                const auto cmd = ui_data::simulation_command_queue.try_pop();
                if (!cmd) break;
                std::visit([&](const auto& c) {
                    batch.apply(c);
                }, *cmd);
            }

            if (batch.restored_checkpoint) {
                step_budget = 0.0;
                since_check = 0;
                last_budget_seconds = config::timer.seconds();
            }

            if (batch.physical_edit || batch.restored_checkpoint) {
                reset_diagnostics_baseline();
            }

            if (batch.bodies_changed) {
                accelerations_at_current_positions.reset(); // Reset stale accelerations

                // If a position "jump" happened: Clear all orbit trails
                if constexpr (config::CLEAR_ORBITS_AFTER_POSITION_EDIT) {
                    if (batch.position_jump) {
                        clear_orbit_histories();
                    }
                }

                // Publish
                config::republish_needed = false;
                publish_snapshot();
                last_publish = std::chrono::steady_clock::now();
            }

            // Delete graph history
            if (batch.restored_checkpoint || batch.clear_graphs) graph_history.clear();

            // Record a new sample
            if ((batch.physical_edit || batch.restored_checkpoint || batch.clear_graphs) && !runtime_config::headless) {
                auto sample = make_graph_sample();
                sample.starts_segment = batch.physical_edit && !batch.restored_checkpoint && !batch.clear_graphs;
                graph_history.record(sample);
            }

            if (batch.checkpoints_changed) {
                // Publish
                config::republish_needed = false;
                publish_snapshot();
                last_publish = std::chrono::steady_clock::now();
            }

            if (!config::timer.is_running()) {
                step_budget = 0.0;
                last_budget_seconds = config::timer.seconds();


                if (batch.requested_steps) {
                    const step_t current = config::steps_simulated.load();

                    const step_t remaining = runtime_config::target_steps
                                                 ? (current < *runtime_config::target_steps
                                                        ? *runtime_config::target_steps - current
                                                        : 0)
                                                 : *batch.requested_steps;

                    const step_t steps_to_simulate = std::min(remaining, *batch.requested_steps);

                    set_step_progress({
                        .busy      = true,
                        .completed = 0,
                        .total     = steps_to_simulate
                    });

                    step_t completed = 0;

                    config::timer.resume();

                    while (completed < steps_to_simulate && !stop_token.stop_requested()) {
                        simulate_step();
                        completed++;

                        if (completed % MAX_STEPS_PER_BATCH == 0) {
                            set_step_progress({
                                .busy      = true,
                                .completed = completed,
                                .total     = steps_to_simulate
                            });

                            publish_if_due();
                        }
                    }

                    config::timer.pause();

                    set_step_progress({
                        .busy      = true,
                        .completed = completed,
                        .total     = steps_to_simulate
                    });

                    config::republish_needed = true;
                }

                if (config::republish_needed) {
                    config::republish_needed = false;
                    publish_snapshot();
                    last_publish = std::chrono::steady_clock::now();
                }

                if (batch.requested_steps) {
                    since_check = 0;
                    last_budget_seconds = config::timer.seconds();

                    set_step_progress({});
                }

                std::this_thread::sleep_for(std::chrono::milliseconds(1000 / config::TARGET_FPS));
                continue;
            }

            if (runtime_config::target_steps.has_value()
                && config::steps_simulated.load() >= *runtime_config::target_steps) {
                config::timer.pause();
                publish_snapshot();
                last_publish = std::chrono::steady_clock::now();
                continue;
            }

            const double speed = runtime_config::target_simulation_speed.load(std::memory_order_relaxed);
            const double steps_per_second = speed * config::SECONDS_PER_YEAR / runtime_config::time_step;

            if (speed <= 0.0) {
                simulate_step();

                if (++since_check >= MAX_STEPS_PER_BATCH) {
                    since_check = 0;
                    publish_if_due();
                }

                continue;
            }

            const double timer_seconds = config::timer.seconds();
            const double elapsed = std::max(0.0, timer_seconds - last_budget_seconds); // Clamped in case the timer is ever set back
            last_budget_seconds = timer_seconds;

            double max_budget = std::max(
                1.0,
                steps_per_second * MAX_CATCH_UP_SECONDS
            );

            step_budget = std::min(
                step_budget + elapsed * steps_per_second,
                max_budget
            );

            const step_t steps_to_run = static_cast<step_t>(std::min(step_budget, static_cast<double>(MAX_STEPS_PER_BATCH)));

            if (steps_to_run == 0) {
                const double seconds_to_next_step = (1.0 - step_budget) / steps_per_second;

                std::this_thread::sleep_for(std::chrono::duration<double>(
                    std::min(seconds_to_next_step, 1.0 / config::TARGET_FPS)
                ));
                continue;
            }

            for (step_t i = 0; i < steps_to_run; ++i) {
                simulate_step();
            }

            step_budget -= static_cast<double>(steps_to_run);
            publish_if_due();
        }
    }
}
