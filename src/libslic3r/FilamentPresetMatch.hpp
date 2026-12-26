#ifndef slic3r_FilamentPresetMatch_hpp_
#define slic3r_FilamentPresetMatch_hpp_

#include <string>
#include <vector>

namespace Slic3r {

class Preset;

// Match the filament name a printer reports ("Vendor Type Subtype", e.g. from an RFID tag) to a
// compatible filament preset by its base name (text before '@', trimmed, case-insensitive).
// Order: a printer vendor's system preset, the user's own preset, a preset from the shared filament
// library, then the system "Generic <type>" preset.
const Preset* match_filament_preset_by_name(const std::vector<const Preset*>& filaments,
                                            const std::string&                name,
                                            const std::string&                type);

} // namespace Slic3r

#endif
