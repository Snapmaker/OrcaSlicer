#ifndef slic3r_GUI_SupportPairRules_hpp_
#define slic3r_GUI_SupportPairRules_hpp_

#include <string>

namespace Slic3r {
namespace GUI {

// Parameter recipe to recommend once an incompatible support / body material
// pair has been detected. Keep this list small and explicit: every recipe is a
// process engineer decision, not something the slicer derives from the
// materials themselves.
enum class SupportPairRecipe {
    None = 0,
    // PLA <-> PETG: 0 top Z, default base pattern, 3 interface layers,
    // interlaced rectilinear interface, 0 interface spacing.
    PlaPetg,
    // HIPS interface over an ABS / ASA body: 0 top Z, 0 interface spacing,
    // interlaced rectilinear interface, independent support layer height off
    // (zero gap needs support layers to follow object layers). HIPS bonds only
    // weakly to styrenic bodies and is limonene soluble, so a dense interface
    // peels off cleanly.
    StyrenicHips,
    // PA / PA-CF interface over a PC body: keep a 0.2 mm top Z gap and only two
    // interface layers — a dense zero-gap interface welds to the PC surface.
    PcPaFamily,
};

// Result of a positive pair detection.
struct SupportPairMatch
{
    SupportPairRecipe recipe { SupportPairRecipe::None };
    std::string       interface_type; // filament_type of the interface filament
    std::string       model_type;     // filament_type of the body material found on a plate
};

// Detects whether the filament at `extruder_id` (0-based preset slot) is an
// incompatible support material for a body material present on any plate.
// Fills `match_out` and returns true on a hit, leaves it untouched otherwise.
bool find_support_pair_match(int extruder_id, SupportPairMatch &match_out);

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_GUI_SupportPairRules_hpp_
