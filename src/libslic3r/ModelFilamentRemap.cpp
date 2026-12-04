///|/ Copyright (c) Snapmaker and Contributors
///|/ OrcaSlicer is released under the terms of the AGPLv3 or higher
///|/
#include "ModelFilamentRemap.hpp"

#include "Model.hpp"
#include "TriangleSelector.hpp"

#include <array>

namespace Slic3r {

namespace {

// Filament-id options that can appear on objects, volumes and layer ranges.
const std::array<const char*, 6> FILAMENT_ID_KEYS = {
    "extruder", "wall_filament", "sparse_infill_filament",
    "solid_infill_filament", "support_filament", "support_interface_filament"
};

void remap_config_filament_ids(ModelConfig& cfg, const std::map<int, int>& remap)
{
    for (const char* key : FILAMENT_ID_KEYS) {
        if (!cfg.has(key))
            continue;
        const int old_id = cfg.opt_int(key);
        const int new_id = remap_filament_id(remap, old_id);
        if (new_id != old_id)
            cfg.set(key, new_id);
    }
}

} // namespace

int remap_filament_id(const std::map<int, int>& remap, int old_id)
{
    if (old_id <= 0)
        return old_id;
    auto it = remap.find(old_id);
    return it == remap.end() ? 1 : it->second;
}

void remap_model_filament_ids(Model& model, const std::map<int, int>& remap, size_t target_count)
{
    // Painted state i is filament i; NONE (0) means "the volume's own filament" and is kept.
    EnforcerBlockerStateMap state_map;
    state_map[0] = EnforcerBlockerType::NONE;
    for (size_t i = 1; i < state_map.size(); ++i)
        state_map[i] = EnforcerBlockerType(remap_filament_id(remap, int(i)));

    for (ModelObject* obj : model.objects) {
        remap_config_filament_ids(obj->config, remap);
        for (auto& [range, range_cfg] : obj->layer_config_ranges)
            remap_config_filament_ids(range_cfg, remap);
        for (ModelVolume* vol : obj->volumes) {
            remap_config_filament_ids(vol->config, remap);
            vol->remap_extruder_ids(target_count, state_map);
        }
    }
}

} // namespace Slic3r
