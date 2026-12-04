///|/ Copyright (c) Snapmaker and Contributors
///|/ OrcaSlicer is released under the terms of the AGPLv3 or higher
///|/
#ifndef slic3r_ModelFilamentRemap_hpp_
#define slic3r_ModelFilamentRemap_hpp_

#include <cstddef>
#include <map>

namespace Slic3r {

class Model;

/// Map a 1-based source filament id to its new 1-based id. Ids missing from
/// `remap` go to filament 1; 0 ("inherit") and negative ids are kept.
int remap_filament_id(const std::map<int, int>& remap, int old_id);

/// Reassign filaments on every object, volume (modifiers included), layer range
/// and painted facet of `model`, mapping old 1-based ids to new ones via `remap`.
/// `target_count` is the number of filaments after remapping; every new id in
/// `remap` must be in [1, target_count].
void remap_model_filament_ids(Model& model, const std::map<int, int>& remap, size_t target_count);

} // namespace Slic3r

#endif // slic3r_ModelFilamentRemap_hpp_
