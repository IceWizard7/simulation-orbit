module;

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <imgui.h>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <raylib.h>
#include <set>  // IWYU pragma: keep
#include <vector>  // IWYU pragma: keep

#include "definitions.hpp"

export module orbit.config;

import orbit.celestial_bodies;
import orbit.timer;
import orbit.utils;

static void print_logo() {
    std::cout << R"(
         ██████╗ ██████╗ ██████╗ ██╗████████╗    ███████╗██╗███╗   ███╗██╗   ██╗██╗      █████╗ ████████╗██╗ ██████╗ ███╗   ██╗
        ██╔═══██╗██╔══██╗██╔══██╗██║╚══██╔══╝    ██╔════╝██║████╗ ████║██║   ██║██║     ██╔══██╗╚══██╔══╝██║██╔═══██╗████╗  ██║
        ██║   ██║██████╔╝██████╔╝██║   ██║       ███████╗██║██╔████╔██║██║   ██║██║     ███████║   ██║   ██║██║   ██║██╔██╗ ██║
        ██║   ██║██╔══██╗██╔══██╗██║   ██║       ╚════██║██║██║╚██╔╝██║██║   ██║██║     ██╔══██║   ██║   ██║██║   ██║██║╚██╗██║
        ╚██████╔╝██║  ██║██████╔╝██║   ██║       ███████║██║██║ ╚═╝ ██║╚██████╔╝███████╗██║  ██║   ██║   ██║╚██████╔╝██║ ╚████║
         ╚═════╝ ╚═╝  ╚═╝╚═════╝ ╚═╝   ╚═╝       ╚══════╝╚═╝╚═╝     ╚═╝ ╚═════╝ ╚══════╝╚═╝  ╚═╝   ╚═╝   ╚═╝ ╚═════╝ ╚═╝  ╚═══╝

        )" << '\n';
}

// POSIX-shell-quote -> fully copy-paste reproducible
static str shell_quote(const str& argument) {
    if (argument.empty()) {
        return "''";
    }

    const bool needs_quoting = std::ranges::any_of(argument, [](const char c) {
        constexpr str_view SAFE = "_-./=:+,@%"; // Characters a POSIX shell never interprets
        return !(std::isalnum(static_cast<unsigned char>(c)) || SAFE.find(c) != str_view::npos);
    });

    if (!needs_quoting) {
        return argument;
    }

    // Wrap in single quotes; turn any ' character into '\''
    str quoted = "'";
    for (const char c : argument) {
        if (c == '\'') {
            quoted += "'\\''";
        } else {
            quoted += c;
        }
    }
    quoted += "'";
    return quoted;
}

export namespace config {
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
    constexpr Color CUSTOM_BODY_DEFAULT_COLOR = {.r = 255, .g = 77, .b = 77, .a = 255};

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

    inline PausableTimer timer;
    inline std::atomic<step_t> steps_simulated = 0;
    inline std::atomic republish_needed = false;

    inline ImFont* imgui_ui_font;
    inline ImFont* imgui_ui_font_small;

    inline constexpr std::size_t NO_BODY = NUM_CELESTIAL_BODIES;
    inline constexpr std::uint64_t NO_BODY_ID = std::numeric_limits<std::uint64_t>::max();

    inline std::atomic<std::uint64_t> center_body_id = 0; // 0 = Sun; NO_BODY_ID = inertial frame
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

export namespace runtime_config {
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

    str invocation_command;
    bool exit_immediately = false;
    bool headless = false;
    int time_step = 900;
    double half_dt_squared = 0.5 * time_step * time_step;
    double half_dt = 0.5 * time_step;
    str time_step_string; // Gets overwritten by set_time_step_string anyway

    double target_total_simulation_time = -1;
#ifdef __EMSCRIPTEN__
    std::atomic<double> target_simulation_speed = 1.0; // Don't run phones flat out
#else
    std::atomic<double> target_simulation_speed = -1.0;
#endif
    std::optional<step_t> target_steps = std::nullopt;

    std::optional<std::filesystem::path> csv_path = std::nullopt;
    std::optional<int> sample_csv_data_every_seconds = std::nullopt;
    std::optional<step_t> sample_csv_data_every_steps = std::nullopt;
    bool csv_live = false;

    bool use_j2 = false;

    bool use_simd = false;

    // ReSharper disable once CppUseAuto
    BodySet body_set = BodySet::all; // Needs explicit type (like in config.hpp defined)

    // ReSharper disable once CppUseAuto
    InteractionSet interaction_set = InteractionSet::full; // Needs explicit type (like in config.hpp defined)

    [[nodiscard]] const char* body_set_name() {
        switch (body_set) {
            case BodySet::all: return "all";
            case BodySet::planets: return "planets";
            case BodySet::dwarf: return "dwarf";
            case BodySet::planet_systems: return "planet-systems";
        }
        return "unknown";
    }

    [[nodiscard]] const char* interaction_set_name() {
        switch (interaction_set) {
            case InteractionSet::full: return "full";
            case InteractionSet::no_moon_moon: return "no-moon-moon";
            case InteractionSet::same_system_moons: return "same-system-moons";
            case InteractionSet::local_moon_systems: return "local-moon-systems";
            case InteractionSet::parent_sun_only: return "parent-sun-only";
        }
        return "unknown";
    }

    void update_body_set(CelestialBodies& celestial_bodies) {
        switch (body_set) {
            case BodySet::all:
                for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
                    celestial_bodies.enabled[i] = true;
                }
                break;
            case BodySet::planets:
                for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
                    celestial_bodies.enabled[i] = i < NUM_CATALOG_PLANETS;
                }
                break;
            case BodySet::dwarf:
                for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
                    celestial_bodies.enabled[i] = i < NUM_CATALOG_PLANETS + NUM_DWARF_PLANETS;
                }
                break;
            case BodySet::planet_systems:
                for (std::size_t i = 0; i < NUM_CATALOG_BODIES; i++) {
                    celestial_bodies.enabled[i] = i < NUM_CATALOG_PLANETS + NUM_DWARF_PLANETS;
                }
                break;
        }
    }

    template <typename T>
    struct ParseRes {
        T val;
        int err;
    };

    ParseRes<double> parse_double(const str& argument_name, const int i, const int argc, char* argv[]) {
        if (i + 1 >= argc) {
            std::cerr << std::format("Error: {} requires a number following it.\n", argument_name);
            return {.val = 0, .err = 1};
        }

        const char* input = argv[i + 1];
        char* end = nullptr;
        errno = 0;
        const double val = std::strtod(input, &end);

        if (end == input || *end != '\0' || errno == ERANGE || !std::isfinite(val)) {
            std::cerr << std::format("Error: \"{}\" is an invalid value for {}.\n", input, argument_name);
            return {.val = 0, .err = 1};
        }

        return {.val = val, .err = 0};
    }

    ParseRes<int> parse_int(const str& argument_name, const int i, const int argc, char* argv[]) {
        if (i + 1 >= argc) {
            std::cerr << std::format("Error: {} requires a number following it.\n", argument_name);
            return {.val = 0, .err = 1};
        }

        const char* input = argv[i + 1];
        char* end = nullptr;
        errno = 0;
        const long val = std::strtol(input, &end, 10);

        if (end == input || *end != '\0' || errno == ERANGE ||
            val < std::numeric_limits<int>::min() || val > std::numeric_limits<int>::max()) {
            std::cerr << std::format("Error: \"{}\" is an invalid value for {}.\n", input, argument_name);
            return {.val = 0, .err = 1};
        }

        return {.val = static_cast<int>(val), .err = 0};
    }

    ParseRes<str> parse_str(const str& argument_name, const int i, const int argc, char* argv[]) {
        if (i + 1 >= argc) {
            std::cerr << std::format("Error: {} requires a string following it.\n", argument_name);
            return {.val = "", .err = 1};
        }

        return {.val = argv[i + 1], .err = 0};
    }

    void set_time_step_string() {
        auto set_string = [](double val, const str& unit) {
            constexpr double epsilon = 1e-6;
            if (std::abs(val - std::round(val)) < epsilon) {
                // effectively ends in .00
                time_step_string = std::format("{} {}", static_cast<int>(val), unit);
            } else {
                time_step_string = std::format("{:.2f} {}", val, unit);
            }
        };

        const auto step = static_cast<double>(time_step);

        if (step < 60) {
            set_string(step, "secs");
        } else if (step < 3'600) {
            set_string(step / 60, "mins");
        } else if (step < 86'400) {
            set_string(step / 3'600, "hrs");
        } else {
            set_string(step / 86'400, "days");
        }
    }

    int parse_cli_args(int argc, char* argv[], CelestialBodies& celestial_bodies) {
        for (int i = 0; i < argc; ++i) {
            if (i > 0) {
                invocation_command += ' ';
            }

            invocation_command += shell_quote(argv[i]);
        }

        // --years=5 -> "--years", "5"; Split only at the first '=' of long options, so values may contain '='
        std::vector<str> normalized_storage;
        normalized_storage.reserve(static_cast<std::size_t>(argc) * 2);

        for (int i = 0; i < argc; ++i) {
            const str_view arg = argv[i];
            const auto eq = arg.find('=');

            if (i > 0 && arg.starts_with("--") && eq != str_view::npos) {
                normalized_storage.emplace_back(arg.substr(0, eq));
                normalized_storage.emplace_back(arg.substr(eq + 1));
            } else {
                normalized_storage.emplace_back(arg);
            }
        }

        // Pointers only after the storage is complete (no reallocation afterwards)
        std::vector<char*> normalized_argv;
        for (auto& s : normalized_storage) normalized_argv.push_back(s.data());

        argc = static_cast<int>(normalized_argv.size());
        argv = normalized_argv.data();

        if (argc >= 2 && (str(argv[1]) == "--help" || str(argv[1]) == "-h")) {
            const str_view invocation = argv[0];

            // Another (argv[2]) argument was supplied; command-specific hel
            if (argc >= 3) {
                print_logo();

                // "--help dt", "--help=dt" and "?help=dt" work like "--help --dt"; single letters are short options ("-h v" = "-h -v")
                const str_view raw_topic = argv[2];
                const str topic = raw_topic.starts_with('-')
                                      ? str(raw_topic)
                                      : (raw_topic.size() == 1 ? "-" : "--") + str(raw_topic);

                if (topic == "-h" || topic == "--help") {
                    std::cout << R"(    -h, --help [OPTION]

    Print an overview of the available options and exit.
    Pass an option after -h or --help to see its detailed help page (with or without the leading dashes, e.g. --help dt).

    Examples
      )" << invocation << R"( --help
      )" << invocation << R"( -h speed
      )" << invocation << R"( --help --dt
)";
                } else if (topic == "-v" || topic == "--version") {
                    std::cout << R"(    -v, --version

    Print the program name and version to stdout output, then exit.
    Pass this option first to display the version without starting a simulation.

    Example
      )" << invocation << R"( --version
)";
                } else if (topic == "--headless") {
                    std::cout << R"(    --headless

    Run without opening the raylib window. The simulation advances as fast as the machine allows, then prints a final state report to stdout.

    Requires a positive --years value that corresponds to a whole number of --dt steps.
    Use --csv PATH and --sample-every-seconds SECONDS to save intermediate positions and velocities.
    --speed is available only in interactive mode.

    Example
      )" << invocation << R"( --headless --years 1 --dt 25
)";
                } else if (topic == "--dt") {
                    std::cout << R"(    --dt SECONDS

    Set the fixed Velocity Verlet integration step in simulated seconds.
    Accepts a positive integer. Default is 900 seconds (15 minutes).

    Smaller steps resolve fast orbital motion more accurately and require more force evaluations for the same simulated duration.
    Large steps can distort or destabilize orbits, especially those of nearby moons.

    A finite --years duration must correspond to a whole number of steps.
    --sample-every-seconds must be a positive multiple of this value (--dt).

    Example
      )" << invocation << R"( --headless --years 1 --dt 25
)";
                } else if (topic == "--years") {
                    std::cout << R"(    --years YEARS

    Set the total simulated duration. One simulation year is exactly 365 days (31,536,000 seconds).
    Fractional years are allowed when the duration corresponds to a whole number of --dt steps, with at least one step.

    In interactive mode, the simulation pauses at the requested duration and the window stays open.
    The default, -1, allows an unlimited run. Headless mode requires a positive finite duration and exits after printing the final state report.

    Example
      )" << invocation << R"( --headless --years 0.5 --dt 900
)";
                } else if (topic == "--speed") {
                    std::cout << R"(    --speed YEARS_PER_SECOND

    Set the initial target playback rate in simulated years per real second. Accepts a positive finite number or -1 to run without a pacing limit.
    The desktop default is -1. The browser default is 1.

    The actual playback rate can be lower if the machine cannot compute enough steps per second.
    --dt still controls the duration of each integration step.

    This option is available only in interactive mode.

    Example
      )" << invocation << R"( --speed 0.5
)";
                } else if (topic == "--csv") {
                    std::cout << R"(    --csv PATH

    Export a time series of positions and velocities to a CSV file.
    Requires --headless and --sample-every-seconds. Quote a path containing spaces. An existing file at the destination is overwritten.

    Each row starts with the step number and elapsed simulated seconds, followed by x, y, and z position (m) and velocity (m/s) components
    for each enabled body, in the simulation's J2000 ecliptic frame. The export includes the initial state and the final state.

    By default, samples are held in memory and written at the end of the run.
    Use --csv-live to write them as the simulation advances.

    Example
      )" << invocation << R"( --headless --years 1 --dt 25 --csv orbit.csv --sample-every-seconds 86400
)";
                } else if (topic == "--sample-every-seconds") {
                    std::cout << R"(    --sample-every-seconds SECONDS

    Set the interval between regular CSV samples in simulated seconds. Requires --csv and --headless.
    The interval must be a positive integer multiple of --dt so every regular sample lands on an integration step.

    The export includes step zero and the final step even when the final step falls between regular samples.
    (If the final step falls on the regular schedule, it appears only once.)

    Example
      )" << invocation << R"( --headless --years 1 --dt 25 --csv daily.csv --sample-every-seconds 86400
)";
                } else if (topic == "--csv-live") {
                    std::cout << R"(    --csv-live

    Open the CSV file at startup and write and flush each sample as it is recorded.
    This keeps memory use from growing with the number of samples and lets you inspect the file during the run.
    Writing and flushing rows during the run can add I/O overhead.

    Requires --headless, --csv PATH, and --sample-every-seconds SECONDS.
    This option doesn't change the layout or schedule of the buffered CSV export.

    Example
      )" << invocation << R"( --headless --years 1 --dt 25 --csv orbit.csv --sample-every-seconds 86400 --csv-live
)";
                } else if (topic == "--j2") {
                    std::cout << R"(    --j2

    Include the leading correction to point-mass gravity due to planetary oblateness.
    The correction depends on distance and direction relative to the planet's spin axis and can cause orbital precession in nearby moons.

    J2 parameters are (by default) available for Earth, Mars, Jupiter, Saturn, Uranus, and Neptune.
    With a reduced --interaction-set, the correction applies only to retained pairs. J2 is off by default and is incompatible with --body-set planet-systems.

    Example
      )" << invocation << R"( --headless --years 1 --dt 5 --j2
)";
                } else if (topic == "--body-set") {
                    std::cout << R"(    --body-set SET

    Choose which catalog bodies are present at startup.

      all             Sun, eight planets, Pluto, and 28 moons (38 bodies, default)
      planets         Sun and eight planets (9 bodies).
      dwarf           Sun, eight planets, and Pluto (10 bodies).
      planet-systems  Sun, eight planets, and Pluto (10 bodies). Each modeled planet or dwarf planet with catalog moons is
                      replaced by one point mass. Its gravitational parameter (GM) is the sum over the system, and its initial
                      position and velocity are GM-weighted averages. Hence, individual moon trajectories are unavailable.

    In planets and dwarf, the retained bodies keep their own masses and initial states.
    Use --disable-body to remove specific bodies from the chosen set.

    planet-systems is incompatible with --j2 and with disabling individual moons.
    Reduced interaction sets require all 38 catalog bodies to be enabled and modelled.

    Example
      )" << invocation << R"( --headless --years 1 --dt 25 --body-set planet-systems
)";
                } else if (topic == "--disable-body") {
                    std::cout << R"(    --disable-body NAME

    Remove a catalog body from the initial simulation, including its gravitational interactions.
    Use its exact, case-sensitive catalog name. Repeat the option to remove multiple bodies.

    This option requires --interaction-set full.

    Under --body-set planet-systems, you may disable a whole system by naming its parent, such as Jupiter.
    Its moons are already included in that system's mass and cannot be disabled individually.

    Example
      )" << invocation << R"( --body-set all --disable-body Moon --disable-body Phobos
)";
                } else if (topic == "--interaction-set") {
                    std::cout << R"(    --interaction-set SET

    Choose which pairs exchange gravitational forces. The reduced sets keep all 38 catalog bodies and omit selected pairs in both directions.
    Planetary system membership follows the catalog. Every set retains all pairs among the Sun, the eight planets, and Pluto.

    Choices and pair counts with all 38 bodies enabled

      full                Keep every pair of enabled bodies (703). Default.
      no-moon-moon        Omit all pairs between moons (325).
      same-system-moons   Omit pairs between moons with different catalog parents. Keep all other pairs (387).
      local-moon-systems  Each moon interacts only with the Sun, its catalog parent, and other moons of that parent (163).
      parent-sun-only     Each moon interacts only with the Sun and its catalog parent (101).

    Reduced sets require --body-set all and are incompatible with --disable-body and --simd. --j2 can be used on retained pairs.

    Example
      )" << invocation << R"( --headless --years 1 --dt 25 --interaction-set same-system-moons
)";
                } else if (topic == "--simd") {
                    std::cout << R"(    --simd
    Use a vectorized kernel (ARM NEON on 64-bit ARM, WebAssembly SIMD in the browser).
    It evaluates full Newtonian point-mass gravity with vector instructions and can reduce runtime.
    Floating-point rounding and summation order can lead to numerical differences from a run using the scalar kernel.

    Requires --interaction-set full.
    Off by default in native builds. In the browser build it is on by default whenever --interaction-set is full.

    With --j2, the correction is added in a separate scalar pass, so --simd has a smaller speed gain than without --j2.

    Example
      )" << invocation << R"( --headless --years 10 --dt 25 --simd --body-set dwarf --disable-body Earth
)";
                } else if (topic == "--no-simd") {
                    std::cout << R"(    --no-simd
    Use the scalar kernel even where the vectorized kernel is the default (browser build),
    for example to compare simulation speed. Has no effect in native builds, where --simd is off by default.
    Cannot be combined with --simd.

    Example
        simulation-orbit.html?no-simd
)";
                } else {
                    std::cerr << std::format("Error: Unexpected argument for the help page: {}.\n", argv[2]);
                    return 1;
                }


                exit_immediately = true;
                return 0;
            }

            print_logo();

            std::cout << R"(    For detailed help on an option, use -h OPTION or --help OPTION.
    Example: )" << invocation << R"( -h --speed
    Each option may be given only once, except --disable-body.

    -v, --version                                 Show version                                                                                             [default: off]
    -h, --help [optional: OPTION (str)]           Show the overview or detailed help for one option                                                        [default: off]
        --years [YEARS (number)]                  Configure total simulation time, -1 for unlimited                                                        [default: -1]
        --dt [SECONDS (int)]                      Configure time step                                                                                      [default: 900]
        --headless                                Run without raylib window                                                                                [default: off]
        --speed [YEARS_PER_SECOND (number)]       Target simulation speed in years per second, -1 for unlimited                                            [default: -1, browser: 1]
        --sample-every-seconds [SECONDS (int)]    Set the physical sampling interval. Must be a multiple of --dt                                           [default: none]
        --csv [PATH (str)]                        Set CSV path for export of positions and velocities                                                      [default: none]
        --csv-live                                Stream CSV rows during simulation instead of writing at the end                                          [default: off]
        --j2                                      Enable planetary oblateness (J2) perturbation on satellites                                              [default: off]
        --body-set [SET (str)]                    Enable only a subset of the available celestial bodies, planet-systems uses barycentric approximation    [default: "all"]
            choices:    ["all", "planets", "dwarf", "planet-systems"]
        --disable-body [NAME (str)]               Disable a catalog body, repeatable                                                                       [default: none]
        --interaction-set [SET (str)]             Enable only a subset of all interactions                                                                 [default: "full"]
            choices:    ["full", "no-moon-moon", "same-system-moons", "local-moon-systems", "parent-sun-only"]
        --simd                                    Use platform-specific SIMD optimizations                                                                 [default: off, browser: on]
        --no-simd                                 Explicitly disable platform-specific SIMD optimizations (web)                                            [default: off]
)";
            exit_immediately = true;
            return 0;
        }

        if (argc >= 2 && (str(argv[1]) == "--version" || str(argv[1]) == "-v")) {
            std::cout << "simulation-orbit v1.0.0-aba\n";
            exit_immediately = true;
            return 0;
        }

        bool simd_explicitly_disabled = false;
        bool limited_years_supplied = false;
        bool speed_supplied = false;
        std::vector<std::size_t> explicitly_disabled_body_indices;

        update_body_set(celestial_bodies);

        std::set<str> supplied_args;
        const std::set<str> repeatable_args{"--disable-body"};

        for (int i = 1; i < argc; i++) {
            str arg = argv[i];

            // Reject repeated options (except repeatable ones)
            if (!repeatable_args.contains(arg) && !supplied_args.insert(arg).second) {
                std::cerr << std::format("Error: {} was already supplied.\n", arg);
                return 1;
            }

            if (arg == "--headless") {
                headless = true;
            } else if (arg == "--dt") {
                auto [val, err] = parse_int("--dt", i, argc, argv);
                if (err != 0) return err;
                time_step = val;
                i++;
            } else if (arg == "--years") {
                auto [val, err] = parse_double("--years", i, argc, argv);
                if (err != 0) return err;
                target_total_simulation_time = val;
                if (val != -1) limited_years_supplied = true;
                i++;
            } else if (arg == "--speed") {
                auto [val, err] = parse_double("--speed", i, argc, argv);
                if (err != 0) return err;
                target_simulation_speed = val;
                speed_supplied = true;
                i++;
            } else if (arg == "--csv") {
                auto [val, err] = parse_str("--csv", i, argc, argv);
                if (err != 0) return err;
                csv_path = val;
                i++;
            } else if (arg == "--sample-every-seconds") {
                auto [val, err] = parse_int("--sample-every-seconds", i, argc, argv);
                if (err != 0) return err;
                sample_csv_data_every_seconds = val;
                i++;
            } else if (arg == "--csv-live") {
                csv_live = true;
            } else if (arg == "--j2") {
                use_j2 = true;
            } else if (arg == "--body-set") {
                auto [val, err] = parse_str("--body-set", i, argc, argv);
                if (err != 0) return err;
                if (val == "all") {
                    body_set = BodySet::all;
                    update_body_set(celestial_bodies);
                } else if (val == "planets") {
                    body_set = BodySet::planets;
                    update_body_set(celestial_bodies);
                } else if (val == "dwarf") {
                    body_set = BodySet::dwarf;
                    update_body_set(celestial_bodies);
                } else if (val == "planet-systems") {
                    body_set = BodySet::planet_systems;
                    update_body_set(celestial_bodies);
                } else {
                    std::cerr << std::format(
                        "Error: \"{}\" is an invalid value for --body-set. Pass \"all\", \"planets\", \"dwarf\" or \"planet-systems\" instead.\n",
                        val
                    );
                    return 1;
                }
                i++;
            } else if (arg == "--disable-body") {
                auto [val, err] = parse_str("--disable-body", i, argc, argv);
                if (err != 0) return err;

                std::optional<std::size_t> celestial_body_index;

                for (std::size_t j = 0; j < NUM_CATALOG_BODIES; j++) {
                    if (celestial_bodies.names[j] == val) {
                        celestial_body_index = j;
                        break;
                    }
                }

                if (!celestial_body_index.has_value()) {
                    std::cerr << std::format("Error: \"{}\" is an invalid value for --disable-body. Pass a valid name instead.\n", val);
                    return 1;
                }

                explicitly_disabled_body_indices.push_back(*celestial_body_index);

                i++;
            } else if (arg == "--interaction-set") {
                auto [val, err] = parse_str("--interaction-set", i, argc, argv);
                if (err != 0) return err;
                if (val == "full") {
                    interaction_set = InteractionSet::full;
                } else if (val == "no-moon-moon") {
                    interaction_set = InteractionSet::no_moon_moon;
                } else if (val == "same-system-moons") {
                    interaction_set = InteractionSet::same_system_moons;
                } else if (val == "local-moon-systems") {
                    interaction_set = InteractionSet::local_moon_systems;
                } else if (val == "parent-sun-only") {
                    interaction_set = InteractionSet::parent_sun_only;
                } else {
                    std::cerr << std::format(
                        "Error: \"{}\" is an invalid value for --interaction-set. Pass \"full\", \"no-moon-moon\", \"same-system-moons\", \"local-moon-systems\" or \"parent-sun-only\" instead.\n",
                        val
                    );
                    return 1;
                }
                i++;
            } else if (arg == "--simd") {
                use_simd = true;
            } else if (arg == "--no-simd") {
                simd_explicitly_disabled = true;
            } else {
                std::cerr << std::format("Error: Unexpected argument '{}'.\n", arg);
                return 1;
            }
        }

        if (use_simd && simd_explicitly_disabled) {
            std::cerr << "Error: --simd and --no-simd cannot be combined.\n";
            return 1;
        }

        if (time_step <= 0) {
            std::cerr << "Error: --dt must be greater than zero.\n";
            return 1;
        }

        if (limited_years_supplied && (!std::isfinite(target_total_simulation_time) || (target_total_simulation_time <= 0.0))) {
            std::cerr << "Error: --years must be a finite number greater than zero (or -1).\n";
            return 1;
        }

        if (headless && !limited_years_supplied) {
            std::cerr << "Error: --headless requires --years.\n";
            return 1;
        }

        if (speed_supplied && target_simulation_speed.load() != -1.0 && target_simulation_speed.load() <= 0.0) {
            std::cerr << "Error: --speed must be greater than zero, or -1 for unlimited.\n";
            return 1;
        }

        if (speed_supplied && headless) {
            std::cerr << "Error: --speed has no effect with --headless.\n";
            return 1;
        }

        if (csv_path.has_value() && !headless) {
            std::cerr << "Error: --csv requires --headless.\n";
            return 1;
        }

        if (csv_path.has_value() != sample_csv_data_every_seconds.has_value()) {
            std::cerr << "Error: --csv requires --sample-every-seconds (and vice-versa).\n";
            return 1;
        }

        if (csv_path.has_value() && csv_path->empty()) {
            std::cerr << "Error: --csv path must not be empty.\n";
            return 1;
        }

        if (csv_live && (!csv_path.has_value() || !sample_csv_data_every_seconds.has_value())) {
            std::cerr << "Error: --csv-live requires --csv and --sample-every-seconds.\n";
            return 1;
        }

        if (sample_csv_data_every_seconds.has_value() && *sample_csv_data_every_seconds <= 0) {
            std::cerr << "Error: --sample-every-seconds must be greater than zero.\n";
            return 1;
        }

        if (sample_csv_data_every_seconds.has_value() && *sample_csv_data_every_seconds % time_step != 0) {
            std::cerr << std::format("Error: --sample-every-seconds ({}) must be a multiple of --dt ({}).\n", *sample_csv_data_every_seconds, time_step);
            return 1;
        }

        if (interaction_set != InteractionSet::full) {
            if (body_set != BodySet::all) {
                std::cerr << "Error: A non-full --interaction-set requires --body-set all.\n";
                return 1;
            }

            if (!explicitly_disabled_body_indices.empty()) {
                std::cerr << "Error: --disable-body cannot be combined with a non-full --interaction-set.\n";
                return 1;
            }
        }

        if (body_set == BodySet::planet_systems && use_j2) {
            std::cerr << "Error: --j2 cannot be combined with --body-set planet-systems; "
                "the barycentric approximation is a spherical point-mass monopole.\n";
            return 1;
        }

        if (body_set == BodySet::planet_systems) {
            for (const std::size_t index : explicitly_disabled_body_indices) {
                if (index < NUM_CATALOG_PLANETS + NUM_DWARF_PLANETS) continue;
                std::cerr << std::format(
                    "Error: --disable-body {} cannot be combined with --body-set planet-systems; "
                    "that moon is already represented inside its parent system.\n",
                    celestial_bodies.names[index]
                );
                return 1;
            }
        }

        target_steps = std::nullopt;
        if (limited_years_supplied) {
            const double requested_steps = target_total_simulation_time * config::SECONDS_PER_YEAR / time_step;
            const double rounded_steps = std::round(requested_steps);
            const double integer_tolerance = 8.0 * std::numeric_limits<double>::epsilon() * std::max(1.0, std::abs(requested_steps));

            // 0x1p64 = 2^64 (as double)
            if (!std::isfinite(requested_steps) || rounded_steps < 1.0 || rounded_steps >= 0x1p64 || std::abs(requested_steps - rounded_steps) > integer_tolerance) {
                std::cerr << std::format(
                    "Error: --years ({}) is not an integer number of --dt ({}) steps.\n",
                    target_total_simulation_time,
                    time_step
                );
                return 1;
            }

            target_steps = static_cast<step_t>(rounded_steps);

            if (csv_path && *target_steps > std::numeric_limits<step_t>::max() / static_cast<step_t>(time_step)) {
                std::cerr << "Error: Simulated seconds exceed the 64-bit CSV timestamp range.\n";
                return 1;
            }
        }

        sample_csv_data_every_steps = std::nullopt;
        if (sample_csv_data_every_seconds.has_value()) {
            sample_csv_data_every_steps = static_cast<step_t>(*sample_csv_data_every_seconds / time_step);
        }

        set_time_step_string();
        half_dt_squared = 0.5 * time_step * time_step;
        half_dt = 0.5 * time_step;

        for (const auto celestial_body_index : explicitly_disabled_body_indices) {
            if (!celestial_bodies.enabled[celestial_body_index]) {
                std::cerr << std::format(
                    "Warning: --disable-body {} has no effect; The body is already disabled (not part of the selected --body-set, or listed more than once).\n",
                    celestial_bodies.names[celestial_body_index]
                );
            }
            celestial_bodies.enabled[celestial_body_index] = false;
        }

#if SIMULATION_HAS_WASM_SIMD
        // Browser build: The vectorized kernel is the default whenever the interaction set allows it
        if (!simd_explicitly_disabled && interaction_set == InteractionSet::full) use_simd = true;
#endif

        if (use_simd) {
            if (interaction_set != InteractionSet::full) {
                std::cerr << "Error: --simd cannot be combined with a non-full --interaction-set.\n";
                return 1;
            }

#if !SIMD_PLATFORM_SUPPORTED
            std::cerr << "Error: --simd is not supported yet for this platform.\n";
            return 1;
#endif
        }

        return 0;
    }
}
