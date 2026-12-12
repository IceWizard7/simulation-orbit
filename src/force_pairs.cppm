module;

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>  // IWYU pragma: keep
#include <vector>  // IWYU pragma: keep

export module orbit.force_pairs;

import orbit.celestial_bodies;
import orbit.config;
import orbit.utils;

export struct PlanetarySystem {
    std::size_t parent_index;
    std::span<const std::size_t> moon_indices;
};

export struct BodyPair {
    std::size_t first_index;
    std::size_t second_index;
};

export namespace force_pairs {
    constexpr std::size_t TOTAL_PAIRS = NUM_CELESTIAL_BODIES * (NUM_CELESTIAL_BODIES - 1) / 2;

    inline std::vector<BodyPair> all_pairs = {};
    inline std::vector<BodyPair> active_pairs = {};

    inline step_t recorded_accelerations = 0;

    void initialize_all_pairs(const CelestialBodies& celestial_bodies) {
        // Call after celestial bodies have been enabled / disabled accordingly

        all_pairs.clear();
        recorded_accelerations = 0;

        for (std::size_t i = 0; i < NUM_CELESTIAL_BODIES; i++) {
            if (!celestial_bodies.enabled[i]) continue;

            for (std::size_t j = i + 1; j < NUM_CELESTIAL_BODIES; j++) {
                if (!celestial_bodies.enabled[j]) continue;
                all_pairs.emplace_back(i, j);
            }
        }
    }

    bool is_sun(const std::size_t body_index) {
        return body_index == 0;
    }

    bool is_moon(const std::size_t body_index, const std::array<PlanetarySystem, 7>& planetary_systems) {
        for (const auto& [parent_index, moon_indices] : planetary_systems) {
            for (const auto& moon_index : moon_indices) {
                if (moon_index == body_index) return true;
            }
        }
        return false;
    }

    bool is_primary(const std::size_t body_index, const std::array<PlanetarySystem, 7>& planetary_systems) {
        // Sun, planet or dwarf planet
        return !is_moon(body_index, planetary_systems);
    }

    bool have_same_parent(const std::size_t body_index1, const std::size_t body_index2,
                          const std::array<PlanetarySystem, 7>& planetary_systems) {
        if (is_primary(body_index1, planetary_systems)) return false;
        if (is_primary(body_index2, planetary_systems)) return false;

        // -> Both are moons

        std::optional<std::size_t> parent_index1;
        std::optional<std::size_t> parent_index2;

        for (const auto& [parent_index, moon_indices] : planetary_systems) {
            for (const auto& moon_index : moon_indices) {
                if (moon_index == body_index1) parent_index1 = parent_index;
                if (moon_index == body_index2) parent_index2 = parent_index;
            }
        }

        return parent_index1.has_value() && parent_index2.has_value() && *parent_index1 == *parent_index2;
    }


    bool is_parent_moon_pair(const std::size_t body_index1, const std::size_t body_index2,
                             const std::array<PlanetarySystem, 7>& planetary_systems) {
        // Either of the indices could be the parent of the other

        for (const auto& [parent_index, moon_indices] : planetary_systems) {
            for (const auto& moon_index : moon_indices) {
                if (body_index1 == moon_index && body_index2 == parent_index) return true;
                if (body_index1 == parent_index && body_index2 == moon_index) return true;
            }
        }

        return false;
    }

    bool belong_to_same_planetary_system(const std::size_t body_index1, const std::size_t body_index2,
                                         const std::array<PlanetarySystem, 7>& planetary_systems) {
        // Checks if both are part of the same planetary system

        std::optional<std::size_t> planetary_index1;
        std::optional<std::size_t> planetary_index2;

        for (const auto& [parent_index, moon_indices] : planetary_systems) {
            if (parent_index == body_index1) planetary_index1 = parent_index;
            if (parent_index == body_index2) planetary_index2 = parent_index;
            for (const auto& moon_index : moon_indices) {
                if (moon_index == body_index1) planetary_index1 = parent_index;
                if (moon_index == body_index2) planetary_index2 = parent_index;
            }
        }

        return planetary_index1.has_value() && planetary_index2.has_value() && *planetary_index1 == *planetary_index2;
    }

    void set_interaction_set(const std::array<PlanetarySystem, 7>& planetary_systems) {
        active_pairs.clear();

        switch (runtime_config::interaction_set) {
            case runtime_config::InteractionSet::full:
                for (const auto& force_pair : all_pairs) {
                    active_pairs.emplace_back(force_pair);
                }
                break;
            case runtime_config::InteractionSet::no_moon_moon:
                for (const auto& force_pair : all_pairs) {
                    if (!is_moon(force_pair.first_index, planetary_systems) ||
                        !is_moon(force_pair.second_index, planetary_systems)) {
                        active_pairs.emplace_back(force_pair);
                    }
                }
                break;
            case runtime_config::InteractionSet::same_system_moons:
                for (const auto& force_pair : all_pairs) {
                    if (is_moon(force_pair.first_index, planetary_systems) &&
                        is_moon(force_pair.second_index, planetary_systems)) {
                        if (have_same_parent(force_pair.first_index, force_pair.second_index, planetary_systems)) {
                            active_pairs.emplace_back(force_pair);
                        }
                    } else {
                        active_pairs.emplace_back(force_pair);
                    }
                }
                break;
            case runtime_config::InteractionSet::local_moon_systems:
                for (const auto& force_pair : all_pairs) {
                    if (is_sun(force_pair.first_index) || is_sun(force_pair.second_index) ||
                        (is_primary(force_pair.first_index, planetary_systems) && is_primary(
                             force_pair.second_index, planetary_systems)) ||
                        belong_to_same_planetary_system(force_pair.first_index, force_pair.second_index,
                                                        planetary_systems)) {
                        active_pairs.emplace_back(force_pair);
                    }
                }
                break;
            case runtime_config::InteractionSet::parent_sun_only:
                for (const auto& force_pair : all_pairs) {
                    if (is_sun(force_pair.first_index) || is_sun(force_pair.second_index) ||
                        (is_primary(force_pair.first_index, planetary_systems) && is_primary(
                             force_pair.second_index, planetary_systems)) ||
                        is_parent_moon_pair(force_pair.first_index, force_pair.second_index, planetary_systems)) {
                        active_pairs.emplace_back(force_pair);
                    }
                }
                break;
        }
    }

    std::size_t active_pair_count() {
        return active_pairs.size();
    }

    std::size_t skipped_pair_count() {
        return all_pairs.size() - active_pairs.size();
    }

    void record_acceleration_evaluation() {
        recorded_accelerations++;
    }

    step_t acceleration_evaluation_count() {
        return recorded_accelerations;
    }

    std::uint64_t pair_evaluation_count() {
        return recorded_accelerations * active_pair_count();
    }
}
