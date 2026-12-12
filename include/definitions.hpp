#pragma once

#if defined(__aarch64__) && defined(__ARM_NEON)
#define SIMULATION_HAS_NEON_SIMD 1
#else
#define SIMULATION_HAS_NEON_SIMD 0
#endif

#if defined(__wasm_simd128__)
#define SIMULATION_HAS_WASM_SIMD 1
#else
#define SIMULATION_HAS_WASM_SIMD 0
#endif

#define SIMD_PLATFORM_SUPPORTED (SIMULATION_HAS_NEON_SIMD || SIMULATION_HAS_WASM_SIMD)
