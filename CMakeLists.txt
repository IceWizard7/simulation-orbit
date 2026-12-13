cmake_minimum_required(VERSION 3.28)

# Enable experimental `import std` module support
if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.5")
    # No experimental gate needed
elseif(CMAKE_VERSION VERSION_GREATER_EQUAL "4.4")
    set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD
            "f35a9ac6-8463-4d38-8eec-5d6008153e7d")
elseif(CMAKE_VERSION VERSION_GREATER_EQUAL "4.3")
    set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD
            "451f2fe2-a8a2-47c3-bc32-94786d8fc91b")
else()
    set(CMAKE_EXPERIMENTAL_CXX_IMPORT_STD
            "d0edc3af-4c50-42ea-a356-e2862fe7a444")
endif()

project(simulation-orbit)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

option(USE_SYSTEM_RAYLIB "Use an installed raylib package" OFF)
option(REPRODUCE_RQ1_ROUNDING "Use the archived RQ1 scalar rounding (Clang only)" OFF)
if(REPRODUCE_RQ1_ROUNDING)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "^(AppleClang|Clang)$")
        message(FATAL_ERROR "REPRODUCE_RQ1_ROUNDING requires Clang.")
    endif()
    set_property(SOURCE src/simulation.cppm APPEND PROPERTY COMPILE_DEFINITIONS REPRODUCE_RQ1_ROUNDING)
endif()
set(RAYLIB_VERSION 6.0)

include(FetchContent)

# Emscripten specific definitions
if(EMSCRIPTEN)
    add_compile_options(-pthread -msimd128)
    add_link_options(-pthread -msimd128)
endif()

if(USE_SYSTEM_RAYLIB)
    find_package(raylib ${RAYLIB_VERSION} CONFIG REQUIRED)
else()
    FetchContent_Declare(
            raylib
            URL https://github.com/raysan5/raylib/archive/refs/tags/${RAYLIB_VERSION}.tar.gz
            DOWNLOAD_EXTRACT_TIMESTAMP OFF
    )

    FetchContent_MakeAvailable(raylib)

    if(APPLE)
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch_raylib_macos.cmake")
        patch_raylib_macos()
    endif()

    target_compile_definitions(raylib PRIVATE
            SUPPORT_FILEFORMAT_JPG=1
    )
endif()

# Dear ImGui (docking-enabled release)
FetchContent_Declare(
        imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG v1.92.7-docking
        GIT_SHALLOW TRUE
)

# raylib integration for ImGui
FetchContent_Declare(
        rlimgui
        GIT_REPOSITORY https://github.com/raylib-extras/rlImGui.git
        GIT_TAG Raylib_6_0
        GIT_SHALLOW TRUE
)

FetchContent_Declare(
        implot
        GIT_REPOSITORY https://github.com/epezent/implot.git
        GIT_TAG 72de27832d1e6299bcc930ce01073d899d420392
)

FetchContent_Declare(
        json
        URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
        DOWNLOAD_EXTRACT_TIMESTAMP OFF
)

FetchContent_MakeAvailable(imgui rlimgui implot json)

if(EMSCRIPTEN AND NOT USE_SYSTEM_RAYLIB)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch_web_hidpi.cmake")
    patch_web_hidpi()
endif()

# Compile Dear ImGui as a static library
add_library(imgui STATIC
        ${imgui_SOURCE_DIR}/imgui.cpp
        ${imgui_SOURCE_DIR}/imgui_draw.cpp
        ${imgui_SOURCE_DIR}/imgui_tables.cpp
        ${imgui_SOURCE_DIR}/imgui_widgets.cpp
        ${imgui_SOURCE_DIR}/imgui_demo.cpp
        ${imgui_SOURCE_DIR}/misc/cpp/imgui_stdlib.cpp
)

# 16-bit indices limit a window to 65,535 vertices, and rlImGui doesn't support VtxOffset to go beyond
# A full graph (default: 16,384 points x 4 vertices per segment + background, text, etc.) exceeds that limit and wraps indices into some triangles
target_compile_definitions(imgui PUBLIC ImDrawIdx=unsigned\ int)

target_include_directories(imgui PUBLIC ${imgui_SOURCE_DIR})

# Compile ImPlot as a static library
add_library(implot STATIC
        ${implot_SOURCE_DIR}/implot.cpp
        ${implot_SOURCE_DIR}/implot_items.cpp
        ${implot_SOURCE_DIR}/implot_demo.cpp
)

target_include_directories(implot PUBLIC ${implot_SOURCE_DIR})

target_link_libraries(implot PUBLIC imgui)

# Compile the raylib ImGui backend as a static library
add_library(rlimgui STATIC
        ${rlimgui_SOURCE_DIR}/rlImGui.cpp
)

target_compile_definitions(rlimgui PRIVATE RLIMGUI_ALWAYS_TRACK_MOUSE)
target_include_directories(rlimgui PUBLIC ${rlimgui_SOURCE_DIR})

target_link_libraries(rlimgui PUBLIC imgui raylib)

add_executable(simulation-orbit
        src/main.cpp
)

set_target_properties(simulation-orbit PROPERTIES
        CXX_SCAN_FOR_MODULES ON
        CXX_MODULE_STD ON
)

target_sources(simulation-orbit
        PRIVATE
        FILE_SET CXX_MODULES
        FILES

        # Main sources
        src/vectors.cppm
        src/utils.cppm
        src/time_units.cppm
        src/timer.cppm
        src/ui/screen_utils.cppm
        src/planet_visual.cppm
        src/celestial_bodies.cppm
        src/simulation.cppm
        src/config.cppm
        src/hierarchy.cppm
        src/orbital_elements.cppm
        src/force_pairs.cppm
        src/graph_history.cppm

        # UI
        src/ui/ui.cppm
        src/ui/shared.cppm
        src/ui/render_2d.cppm
        src/ui/render_3d.cppm
        src/ui/imgui_helpers.cppm
        src/ui/windows.cppm
        src/ui/generic_helpers.cppm
        src/ui/graphs.cppm
        src/ui/loading.cppm
        src/ui/state_io.cppm
)

# Emscripten specific definitions
if(EMSCRIPTEN)
    set_target_properties(simulation-orbit PROPERTIES
            SUFFIX ".html"
            LINK_DEPENDS "${PROJECT_SOURCE_DIR}/web/shell.html"
    )

    target_link_options(simulation-orbit PRIVATE
            "-sMIN_WEBGL_VERSION=2"
            "-sMAX_WEBGL_VERSION=2"

            "SHELL:--shell-file ${PROJECT_SOURCE_DIR}/web/shell.html"
            "SHELL:--preload-file ${PROJECT_SOURCE_DIR}/resources/JetBrainsMono-Regular.ttf@/resources/JetBrainsMono-Regular.ttf"

            "-sALLOW_MEMORY_GROWTH=1"
            "-sINITIAL_MEMORY=256MB"
            "-sMAXIMUM_MEMORY=4GB"

            "-sPTHREAD_POOL_SIZE=2"
            "-sFETCH=1"
    )

    add_custom_command(TARGET simulation-orbit POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${PROJECT_SOURCE_DIR}/web/coi-serviceworker.min.js"
            "$<TARGET_FILE_DIR:simulation-orbit>"
            # Textures are fetched at runtime (only the font is preloaded), so serve them next to the page
            COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${PROJECT_SOURCE_DIR}/resources"
            "$<TARGET_FILE_DIR:simulation-orbit>/resources"
    )
endif()

# Dependents before their dependencies: raylib after rlimgui, so static linking doesn't repeat it
target_link_libraries(simulation-orbit PRIVATE
        rlimgui
        implot
        raylib
        nlohmann_json::nlohmann_json
)

target_include_directories(simulation-orbit PRIVATE include)

# Required when linking raylib statically on macOS
if(APPLE AND USE_SYSTEM_RAYLIB)
    target_link_libraries(simulation-orbit PRIVATE
            "-framework IOKit"
            "-framework Cocoa"
            "-framework OpenGL"
    )
endif()

# Enable the optimizations only for native release builds (emcc also uses Clang; native CPU flags are meaningless for wasm)
# Clang spells the flag differently per architecture: -mcpu on ARM, -march on x86
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
    set(NATIVE_CPU_FLAG -mcpu=native)
else()
    set(NATIVE_CPU_FLAG -march=native)
endif()

target_compile_options(simulation-orbit PRIVATE
        $<$<AND:$<CONFIG:Release>,$<CXX_COMPILER_ID:AppleClang,Clang>,$<NOT:$<BOOL:${EMSCRIPTEN}>>>:
        -O3
        ${NATIVE_CPU_FLAG}
        >
)
