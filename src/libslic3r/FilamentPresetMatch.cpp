#include "FilamentPresetMatch.hpp"
#include "Preset.hpp"

#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/trim.hpp>

namespace Slic3r {

static std::string filament_base_name(const std::string& preset_name)
{
    std::string base = preset_name.substr(0, preset_name.find('@'));
    boost::algorithm::trim(base);
    return base;
}

template<class Accept>
static const Preset* find_by_base_name(const std::vector<const Preset*>& filaments, const std::string& wanted, Accept accept)
{
    for (const Preset* preset : filaments)
        if (preset != nullptr && preset->is_compatible && accept(*preset) &&
            boost::algorithm::iequals(filament_base_name(preset->name), wanted))
            return preset;
    return nullptr;
}

const Preset* match_filament_preset_by_name(const std::vector<const Preset*>& filaments,
                                            const std::string&                name,
                                            const std::string&                type)
{
    if (name.empty())
        return nullptr;
    if (const Preset* preset = find_by_base_name(filaments, name, [](const Preset& p) { return p.is_system; }))
        return preset;
    // Third-party RFID tags name vendors that ship no system preset for this printer; a user preset
    // with that name is the one the user made for it (#1317).
    if (const Preset* preset = find_by_base_name(filaments, name, [](const Preset& p) { return p.is_user(); }))
        return preset;
    return find_by_base_name(filaments, "Generic " + type, [&type](const Preset& p) {
        return p.is_system && boost::algorithm::iequals(p.config.opt_string("filament_type", 0u), type);
    });
}

} // namespace Slic3r
