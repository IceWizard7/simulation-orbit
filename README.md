<div align="center">
  <h3 align="center">Orbit simulation</h3>

  <p align="center">
    C++23 & raylib N-body simulator, developed for a research project
    <br />
    <br />
    <a href="#1-features">Features</a> •
    <a href="#2-running-the-c-simulator">Running the C++ simulator</a> •
    <a href="#3-analysis">Analysis</a> •
    <a href="#4-research-status">Research status</a> •
    <a href="#5-attribution-and-licensing">Attribution</a>
  </p>
</div>

<!--<div align="center">
  <img src="screenshots/1.png" alt="Solar system (3D)" width="250">
  <img src="screenshots/2.png" alt="Jupiter & 4 moons (3D)" width="250">
  <img src="screenshots/3.png" alt="Jupiter & 4 moons, graphs, diagnostics (3D)" width="250">
  <img src="screenshots/4.png" alt="Urans and 5 moons, checkpoints (2D)" width="250">
  <img src="screenshots/5.png" alt="Solar system, editing inspectors (2D)" width="250">
  <img src="screenshots/6.png" alt="Solar system after mass modifications (2D)" width="250">
  <img src="screenshots/7.png" alt="Solar system relative to Jupiter (2D)" width="250">
</div>-->
<br>

[▶ Try it out yourselves in the browser!](https://icewizard7.github.io/simulation-orbit/)

## 1. Features

- Double-precision Newtonian gravity for 38 bodies (Velocity Verlet)
- Optional planetary J2, barycentric planet systems, and interaction pruning
- Interactive 2D/3D views with textures, orbit trails, and camera following
- Edit, create, and delete bodies at runtime, with a trajectory preview
- Customizable graphs and orbital elements
- Checkpoints, reset, and single/N-step execution
- Energy, momentum, and barycentre-drift diagnostics
- State import/export (JSON), history and graph export (CSV, PNG)
- Simulated date and local time
- Desktop and browser support, headless runs with CSV export
- Comparisons against reference runs and NASA/JPL Horizons

### 1.1 Initial conditions

Initial positions and velocities represent:

- Epoch: 1800-01-03 00:00 TDB
- Origin: Solar-system barycentre
- Frame: J2000 ecliptic

A project year is defined as exactly 365 days: `1 year = 365 * 86,400 seconds`

Hover over `TIME` in the UI to see the simulated epoch as a Julian Date (JDTDB) and a Gregorian calendar timestamp in TDB.

### 1.2 Model limitations

The model currently omits:

- General relativity
- Higher gravity harmonics (e.g. J4, J6)
- Asteroids, comets, and many natural satellites (It includes 28 moons but omits many other known natural satellites)
- Tides
- Radiation pressure
- Atmospheric effects
- Collisions and finite-size gravitational interactions
- Planetary spin evolution and back-reaction torques

### 1.3 Accuracy and validation

Three different sources of deviation are evaluated separately:

- **Numerical error**: Deviation introduced by the finite timestep and floating-point arithmetic. The timestep-dependent
  integration error is estimated through convergence tests and comparisons with smaller-timestep runs of the same
  physical model. Floating-point roundoff is present but is not currently isolated or quantified separately.
- **Approximation error**: Error introduced by optimizations such as removing moons or replacing planet–moon systems
  with barycentric point masses. These configurations are compared with the full 38-body simulation using identical
  initial conditions, timesteps, and sampling intervals.
- **Model error**: The difference between the simulated trajectories and NASA/JPL Horizons ephemerides. This includes
  missing physical effects and bodies, so it must not be interpreted as numerical integration error alone.

Planetary errors are normally measured relative to the Sun, while moon errors are measured relative to their parent
planet. Planet-system approximations are compared using their GM-weighted barycentres. The analysis tools report
endpoint errors as well as maximum and RMS time-series errors; moon comparisons additionally include radial,
along-track, cross-track, and unwrapped phase errors.

The current results should be considered provisional. Final validated accuracy results and their exact reproduction
settings will accompany the completed research project.

## 2. Running the C++ simulator

### 2.1 Requirements

C++ Simulator:

- CMake 3.30 or newer and Ninja 1.11 or newer
- A C++23 toolchain with `std::format` and CMake-compatible module dependency scanning. For Clang, install the matching `clang-scan-deps`. On macOS, use Homebrew LLVM.
- OpenGL (`--headless` does not open a window, but still builds and links raylib/OpenGL dependencies)

Analyze script (`analyze.py`):

- Python 3.12 or newer
- Python package `requests`

### 2.2 Building

By default, CMake downloads and builds raylib 6.0:

```bash
cmake -S . -B cmake-build-release -DCMAKE_BUILD_TYPE=Release -G Ninja
cmake --build cmake-build-release --parallel
```

On macOS, Apple clang cannot scan modules; point CMake at Homebrew LLVM by adding
`-DCMAKE_CXX_COMPILER=$(brew --prefix llvm)/bin/clang++` to the configure command.
If configuring fails because CMake cannot find the `std` module for `import std`, also add
`-DCMAKE_CXX_STDLIB_MODULES_JSON=$(brew --prefix llvm)/lib/c++/libc++.modules.json`.

To use an installed raylib 6.0 or newer with its CMake package configuration instead:

```bash
cmake -S . -B cmake-build-system -DCMAKE_BUILD_TYPE=Release -DUSE_SYSTEM_RAYLIB=ON -G Ninja
cmake --build cmake-build-system --parallel
```

For a custom installation, add `-DCMAKE_PREFIX_PATH=/path/to/raylib-prefix` or
`-Draylib_DIR=/path/to/raylib-prefix/lib/cmake/raylib` to the configure command.
The installed library must include JPEG support to load the bundled textures.
With `USE_SYSTEM_RAYLIB=ON`, configuration fails if a compatible package is missing;
there is no download fallback. The option defaults to `OFF`.

For building with Emscripten see [section 2.7](#27-running-in-the-browser-emscripten).

### 2.3 CLI options

Available CLI options:

```bash
./cmake-build-release/simulation-orbit --help
```

### 2.4 Running

Runtime assets require repository-relative paths, so launch the program from the repository root.

Start the simulator visualization:

```bash
./cmake-build-release/simulation-orbit
```

### 2.5 Interactive controls

| Input                                   | Action                                                   |
|-----------------------------------------|----------------------------------------------------------|
| `Space`                                 | Pause or resume                                          |
| `T`                                     | Switch between 2D and 3D                                 |
| `L`                                     | Collapse or expand the legend                            |
| `O`                                     | Toggle all orbit trails                                  |
| `M`                                     | Toggle moon trails while orbit trails are enabled        |
| `R`                                     | Reset the view, including zoom and camera following      |
| `0`–`9`                                 | Set the coordinate origin to the Sun, a planet, or Pluto |
| `^` (QWERTZ; key code 161)              | Return to the stored inertial coordinate frame           |
| Mouse wheel                             | Zoom; anchored to the cursor in 2D                       |
| Trackpad / touch                        | Browser-only; Zoom (anchored to the position in 2D)      |
| `+` / `-` (QWERTZ; key codes `]` / `/`) | Zoom using the keyboard                                  |
| Left-click body or legend name          | Open or close its inspector                              |
| Left-click legend circle                | Show or hide the body and its trails                     |
| Left-drag on empty scene space          | Pan in 2D; rotate in 3D                                  |
| Right-click / double-tap (2D)           | Create a body there                                      |
| Drop an image / `.json`                 | Set a texture (Create window, inspector) / import state  |
| Arrow keys / `WASD`                     | Rotate the 3D camera                                     |
| `Shift`                                 | Accelerate zoom and keyboard camera rotation             |
| `F3`                                    | Toggle the developer debug overlay                       |

The toolbar provides pause/resume, view reset, 2D/3D switching, body-size modes, marker scaling, and an ORIGIN selector.

Open Tools to:

- Toggle orbit trails and adjust simulation speed
- Save or restore Checkpoints, or reset the simulation to its initial state
- Open Diagnostics for energy, linear momentum, and barycentre drift
- Create customizable Graphs
- Orbital elements can include a planet's bound moons ("Include moons")
  Advance one or N steps while paused
- Create bodies
- Export history (CSV) or state (JSON), and import a state

Body inspectors provide:

- Edit relative to: Choose absolute or body-relative position and velocity
- Enter or the inline checkmark: Commit an edited field
- Escape while editing: Discard the current draft
- Copy values: Copy the current simulation values in the selected reference frame
- Go to (2D), Follow, and Stop following: Control the camera
- Set origin: Change the coordinate frame used by the scene and trails
- New graph: Open a graph for the selected body
- Rename, recolor, retexture, or delete the body

The Create body window places a new body by click (position) and drag (velocity), and previews its two-body orbit.
Textures: Drop an equirectangular PNG/JPG image (2:1); They show in 3D only.

Camera following, the scene's coordinate origin, and the inspector's editing reference are independent.
Reset view (R) changes the camera; Reset simulation under Checkpoints restores the physical state.

Exports go to `exports/` on desktop and are downloaded in the browser. They are for exploring; For research data, use
`--headless --csv`.

### 2.6 CLI arguments

Full help: `./cmake-build-release/simulation-orbit --help` (or `-h OPTION` for one option).

| Option                     | Description                                                                          | Default             |
|----------------------------|--------------------------------------------------------------------------------------|---------------------|
| `-v`, `--version`          | Show version                                                                         |                     |
| `-h`, `--help [OPTION]`    | Overview, or detailed help for one option                                            |                     |
| `--years N`                | Total simulation time, `-1` = unlimited                                              | `-1`                |
| `--dt SECONDS`             | Time step                                                                            | `900`               |
| `--headless`               | Run without a window                                                                 | off                 |
| `--speed N`                | Target speed in years/second, `-1` = unlimited                                       | `-1` (browser: `1`) |
| `--csv PATH`               | Export positions and velocities to CSV (needs `--headless`)                          | none                |
| `--sample-every-seconds S` | CSV sampling interval, multiple of `--dt`                                            | none                |
| `--csv-live`               | Stream CSV rows during the run (instead of afterwards)                               | off                 |
| `--j2`                     | Planetary oblateness (J2) on satellites                                              | off                 |
| `--body-set SET`           | `all`, `planets`, `dwarf`, `planet-systems` (barycentric)                            | `all`               |
| `--disable-body NAME`      | Disable a catalog body; repeatable                                                   | none                |
| `--interaction-set SET`    | `full`, `no-moon-moon`, `same-system-moons`, `local-moon-systems`, `parent-sun-only` | `full`              |
| `--simd`                   | Platform-specific SIMD kernel                                                        | off (browser: on)   |
| `--no-simd`                | Explicitly disable platform-specific SIMD optimizations (web)                        | off                 |

Each option may be given only once, except `--disable-body`, which can be repeated.

Examples:

```bash
# All 38 celestial bodies, unlimited years, 15 min steps (default)
./cmake-build-release/simulation-orbit

# 20 years in headless mode
./cmake-build-release/simulation-orbit --headless --years 20

# 100 years with J2, planets only
./cmake-build-release/simulation-orbit --dt 900 --years 100 --j2 --body-set planets

# (Live) CSV export (requires --headless and --sample-every-seconds)
./cmake-build-release/simulation-orbit --headless --years 1 --csv run.csv --sample-every-seconds 86400 --csv-live
```

### 2.7 Running in the browser (Emscripten)

Requires an activated [emsdk](https://emscripten.org/docs/getting_started/downloads.html)
(`source /path/to/emsdk/emsdk_env.sh`).

```bash
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release -G Ninja
cmake --build build-web --parallel
emrun build-web/simulation-orbit.html
```

CLI arguments are passed as URL query parameters: `name=value` for options, just `name` for flags, joined with `&` (or
after `--` when using `emrun`):

```bash
emrun build-web/simulation-orbit.html -- --dt 900 --body-set planets
# equivalent URL: http://localhost:6931/simulation-orbit.html?dt=900&body-set=planets
```

They also work on the live site (e.g. https://icewizard7.github.io/simulation-orbit/?body-set=planets&speed=2).

The browser uses `--simd` by default (disable using `--no-simd`) and needs Chrome/Edge 91+, Firefox 89+ or Safari 16.4+.
Interactive exports are downloaded; `--headless` and `--csv` only write to Emscripten's in-memory filesystem.

## 3. Analysis

List available commands:

```bash
python3 analyze.py
```

### 3.1 Comparing simulation endpoints against NASA/JPL Horizons data

Capture output:

```bash
./cmake-build-release/simulation-orbit --headless --years 1 --dt 900 > run.txt
```

Analyze:

```bash
python3 analyze.py analyze run.txt
```

If no input file is specified, `analyze.py` will read from standard input:

```bash
./cmake-build-release/simulation-orbit --headless --years 1 --dt 900 | python3 analyze.py analyze
```

### 3.2 Comparing simulator runs

Compare body-centre endpoints:

```bash
python3 analyze.py compare reference.txt candidate.txt
```

Compare CSV time series:

```bash
python3 analyze.py compare-csv reference.csv candidate.csv
```

### 3.3 Comparing planetary-system barycentres

When comparing the full 38-body simulation with models that remove the moons or replace each planet–moon system with a
single barycentric point mass, use the system-aware commands:

```bash
python3 analyze.py analyze-systems run.txt
python3 analyze.py compare-systems reference.txt candidate.txt
python3 analyze.py compare-systems-csv reference.csv candidate.csv
```

## 4. Research status

> [!IMPORTANT]
> This project is being developed as part of an Austrian **Abschließende Arbeit** (ABA). The completed paper and final
> research results are expected to be made available around March 2028.

## 5. Attribution and licensing

### 5.1 Scientific data

Initial positions, velocities, and most standard gravitational parameters (GM) were obtained from
the [NASA/JPL Horizons System](https://ssd.jpl.nasa.gov/horizons/), operated by the Jet Propulsion Laboratory Solar
System Dynamics Group.

Planetary equatorial radii are taken from
the [JPL Planetary Physical Parameters](https://ssd.jpl.nasa.gov/planets/phys_par.html). Sources for the J2 coefficients
and pole orientations are documented alongside the corresponding values in [`analyze.py`](analyze.py).

A small number of gravitational parameters unavailable directly from Horizons use documented fallback values or
estimates. These are identified in `analyze.py`.

NASA and JPL do not endorse this project.

### 5.2 Software and font

- [raylib](https://www.raylib.com/) by Ramon Santamaria and contributors, used under
  the [raylib zlib/libpng license](https://github.com/raysan5/raylib/blob/master/LICENSE).
- [Dear ImGui](https://github.com/ocornut/imgui) by Omar Cornut and contributors (MIT).
- [ImPlot](https://github.com/epezent/implot) by Evan Pezent and contributors (MIT).
- [rlImGui](https://github.com/raylib-extras/rlImGui) by Jeffery Myers and contributors (zlib).
- [JSON for Modern C++](https://github.com/nlohmann/json) by Niels Lohmann (MIT).
- [JetBrains Mono](https://www.jetbrains.com/lp/mono/) by JetBrains, distributed under
  the [SIL Open Font License 1.1](resources/licenses/JetBrainsMono-OFL-1.1.txt).

### 5.3 Visual assets

The following runtime textures are provided
by [Solar System Scope](https://genesis-horizon.solarsystemscope.com/textures/) under
the [Creative Commons Attribution 4.0 International license](https://creativecommons.org/licenses/by/4.0/):

- Sun
- Mercury
- Venus surface
- Earth
- Mars
- Jupiter
- Saturn
- Uranus
- Neptune
- Moon
- Milky Way background
- (unused) Stars background

Required attribution:

> Planetary textures © Solar System Scope, licensed under CC BY 4.0.

The Io, Europa, Ganymede, and Callisto textures are © James
Hastings-Trew / [Planet Pixel Emporium](https://planetpixelemporium.com/planets.html). They are used under the website’s
texture-map usage terms, which permit their use for real-time rendering but restrict redistribution of the unmodified
maps as a standalone texture collection.

### 5.4 Additional code

- [coi-serviceworker](https://github.com/gzuidhof/coi-serviceworker) by Guido Zuidhof (MIT, see
  `web/licenses/coi-serviceworker-MIT.txt`): Enables cross-origin isolation (needed for pthreads) on GitHub Pages.

### 5.5 License scope

The project’s source code is licensed under the [Apache License 2.0](LICENSE). This license does not automatically apply
to bundled fonts, textures, scientific data, or other third-party material; those resources remain subject to their
respective terms.
