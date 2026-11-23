#include "U1EntryConversion.hpp"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>
#include <nlohmann/json.hpp>

#include "libslic3r/I18N.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/utils.hpp"
#include "u1c/threemf_engine.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace Slic3r {

struct U1EntryReportCollector
{
    std::mutex                                  mutex;
    nlohmann::json                              project;
    std::map<mz_uint, std::vector<std::string>> warnings;
};

namespace {

constexpr const char* PROJECT_SETTINGS = "Metadata/project_settings.config";
constexpr const char* MODEL_SETTINGS   = "Metadata/model_settings.config";

thread_local U1EntryConversionContext* current_context = nullptr;

struct Library
{
#ifdef _WIN32
    HMODULE module = nullptr;
#else
    void* module = nullptr;
#endif
    u1c::ThreemfEngine* engine = nullptr;

    Library()
    {
        const auto resources  = std::filesystem::u8path(resources_dir());
        const auto assets     = resources / "u1c";
        const auto asset_path = assets.u8string();
#ifdef _WIN32
        module            = LoadLibraryW((assets / "3mf_engine.dll").c_str());
        const auto symbol = [this](const char* name) { return module ? GetProcAddress(module, name) : nullptr; };
#else
#ifdef __APPLE__
        if (resources.filename() == "Resources") {
            const auto bundled = resources.parent_path() / "Frameworks" / "lib3mf_engine.dylib";
            module             = dlopen(bundled.c_str(), RTLD_NOW | RTLD_LOCAL);
        }
        if (!module) {
            module = dlopen((assets / "lib3mf_engine.dylib").c_str(), RTLD_NOW | RTLD_LOCAL);
        }
#else
        module = dlopen((assets / "lib3mf_engine.so").c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        const auto symbol = [this](const char* name) { return module ? dlsym(module, name) : nullptr; };
#endif
        const auto make        = reinterpret_cast<decltype(&u1c_make_threemf_engine)>(symbol("u1c_make_threemf_engine"));
        const auto abi_version = reinterpret_cast<decltype(&u1c_threemf_engine_abi_version)>(symbol("u1c_threemf_engine_abi_version"));
        auto*      candidate   = make && abi_version && abi_version() == u1c::threemf_engine_abi_version ? make() : nullptr;
        if (!candidate) {
            BOOST_LOG_TRIVIAL(warning) << "U1 entry conversion library is unavailable or incompatible";
            return;
        }
        if (auto initialized = candidate->init(asset_path); !initialized) {
            BOOST_LOG_TRIVIAL(warning) << "U1 entry conversion initialization failed: " << initialized.error().message();
            return;
        }
        engine = candidate;
    }

    ~Library()
    {
        if (module) {
#ifdef _WIN32
            FreeLibrary(module);
#else
            dlclose(module);
#endif
        }
    }
};

std::string entry_name(mz_zip_archive& archive, mz_uint index)
{
    const auto length = mz_zip_reader_get_filename(&archive, index, nullptr, 0);
    if (length == 0)
        throw std::runtime_error("could not read source 3MF entry name");
    std::string name(length, '\0');
    if (mz_zip_reader_get_filename(&archive, index, name.data(), length) != length)
        throw std::runtime_error("could not read source 3MF entry name");
    name.pop_back();
    if (name.find('\0') != std::string::npos)
        throw std::runtime_error("3MF entry name contains a null character");
    return name;
}

std::string read_entry(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat, std::string_view path)
{
    if (stat.m_uncomp_size > std::string{}.max_size()) {
        throw std::runtime_error("3MF entry is too large: " + std::string(path));
    }
    std::string bytes(static_cast<size_t>(stat.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&archive, stat.m_file_index, bytes.data(), bytes.size(), 0)) {
        throw std::runtime_error("could not read 3MF entry " + std::string(path));
    }
    return bytes;
}

struct SourceEntries
{
    mz_zip_archive& archive;
    U1EntryCache&   cache;

    const std::string& read(std::string_view path)
    {
        const std::string name(path);
        const int         index = mz_zip_reader_locate_file(&archive, name.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
        if (index < 0) {
            throw std::runtime_error("could not locate 3MF entry " + name);
        }
        if (const auto found = cache.find(index); found != cache.end()) {
            return *found->second;
        }

        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&archive, index, &stat)) {
            throw std::runtime_error("could not locate 3MF entry " + name);
        }
        auto bytes = std::make_shared<const std::string>(read_entry(archive, stat, path));
        return *cache.emplace(stat.m_file_index, std::move(bytes)).first->second;
    }

    u1c::Result<std::string_view> read_model(std::string_view path)
    {
        try {
            return std::string_view(read(path));
        } catch (const std::runtime_error& failure) {
            return u1c::fail(u1c::ErrorCode::InputReadFailed, failure.what());
        }
    }
};

template<class T> T checked(u1c::Result<T> result)
{
    if (!result) {
        throw std::runtime_error(result.error().message());
    }
    return std::move(result).value();
}

const Preset* select_u1_printer(const PresetCollection& printers)
{
    auto is_u1 = [](const Preset& preset) {
        const auto* model = preset.config.option<ConfigOptionString>("printer_model");
        return model && model->value == "Snapmaker U1";
    };
    // The edited preset includes retained changes that the saved preset does not contain.
    const Preset& current = printers.get_edited_preset();
    if (is_u1(current)) {
        return &current;
    }
    // Prefer the installed default variant when no U1 is currently selected.
    const Preset* fallback = printers.find_preset("Snapmaker U1 (0.4 nozzle)", false);
    if (fallback && fallback->is_system && fallback->is_visible && is_u1(*fallback)) {
        return fallback;
    }
    // Name ordering makes selection independent of preset collection insertion order.
    const Preset* installed = nullptr;
    for (const Preset& preset : printers) {
        if (preset.is_visible && !preset.is_default && is_u1(preset) && (!installed || preset.name < installed->name)) {
            installed = &preset;
        }
    }
    if (installed) {
        return installed;
    }
    // An uninstalled default can be converted now and registered after a successful import.
    return fallback && fallback->is_system && is_u1(*fallback) ? fallback : nullptr;
}

/** @return Project JSON encoding for a typed native configuration option. */
nlohmann::json process_value(const ConfigOption& option)
{
    if (!option.is_scalar()) {
        return static_cast<const ConfigOptionVectorBase&>(option).vserialize();
    }
    if (option.type() == coString) {
        return static_cast<const ConfigOptionString&>(option).value;
    }
    return option.serialize();
}

/** @return Process-owned values, excluding identity and compatibility metadata. */
nlohmann::json process_values(const DynamicPrintConfig& config)
{
    auto values = nlohmann::json::object();
    for (const std::string& key : Preset::print_options()) {
        if (key == "inherits" || key == "print_settings_id" || key == "compatible_printers" || key == "compatible_printers_condition") {
            continue;
        }
        if (const ConfigOption* option = config.option(key)) {
            values[key] = process_value(*option);
        }
    }
    return values;
}

/** @brief Restores saved process identity and rebuilds its differences against the local parent. */
std::string restore_process(std::string_view bytes, const U1ProcessSnapshot& process, const std::vector<std::string>& kernel_keys)
{
    auto config = nlohmann::json::parse(bytes);
    if (!config.is_object() || !config.contains("filament_colour") || !config["filament_colour"].is_array() ||
        config["filament_colour"].empty()) {
        throw std::runtime_error("Converted project has invalid process configuration metadata");
    }

    const size_t count = config["filament_colour"].size() + 2;
    for (const char* key : {"different_settings_to_system", "inherits_group", "compatible_machine_expression_group"}) {
        if (!config.contains(key)) {
            config[key] = nlohmann::json::array();
        }
        auto& group = config[key];
        if (!group.is_array() || group.size() > count ||
            !std::all_of(group.begin(), group.end(), [](const auto& value) { return value.is_string(); })) {
            throw std::runtime_error("Converted project has invalid process preset groups");
        }
        while (group.size() < count) {
            group.push_back("");
        }
    }

    const auto values = process_values(process.config);
    const auto parent = process_values(process.parent_config);
    for (auto it = values.begin(); it != values.end(); ++it) {
        if (std::find(kernel_keys.begin(), kernel_keys.end(), it.key()) == kernel_keys.end()) {
            config[it.key()] = it.value();
        }
    }

    auto&                    process_diff = config["different_settings_to_system"][0];
    std::vector<std::string> kernel_diff;
    if (!unescape_strings_cstyle(process_diff.get_ref<const std::string&>(), kernel_diff)) {
        throw std::runtime_error("Converted project has invalid process preset differences");
    }
    std::set<std::string> changed(kernel_diff.begin(), kernel_diff.end());
    for (const std::string& key : Preset::print_options()) {
        if (config.contains(key) && (values.contains(key) || parent.contains(key))) {
            if (!parent.contains(key) || config[key] != parent[key]) {
                changed.insert(key);
            } else {
                changed.erase(key);
            }
        }
    }
    process_diff                = escape_strings_cstyle(std::vector<std::string>(changed.begin(), changed.end()));
    config["inherits_group"][0] = process.inherits;
    config["print_settings_id"] = process.preset_name;
    if (const auto* condition = process.config.option<ConfigOptionString>("compatible_printers_condition")) {
        config["compatible_machine_expression_group"][0] = condition->value;
    }
    if (const auto* printers = process.config.option<ConfigOptionStrings>("compatible_printers")) {
        config["print_compatible_printers"] = printers->values;
    }
    return config.dump();
}

U1EntryRead read_converted_entry(u1c::ThreemfEngine&                     engine,
                                 const u1c::conv::EntryConversionPlan&   plan,
                                 const std::string&                      root_path,
                                 mz_zip_archive&                         archive,
                                 const mz_zip_archive_file_stat&         stat,
                                 U1EntryBytes                            source,
                                 U1EntryKind                             kind,
                                 const std::optional<U1ProcessSnapshot>& process,
                                 U1EntryReportCollector*                 report)
{
    auto       path                = entry_name(archive, stat.m_file_index);
    const bool is_metadata         = kind == U1EntryKind::Metadata;
    const bool is_project_settings = path == PROJECT_SETTINGS;
    const bool is_model_settings   = path == MODEL_SETTINGS;
    if (!is_metadata && !is_project_settings && !is_model_settings && path != root_path && !boost::algorithm::ends_with(path, ".model")) {
        return {std::move(source)};
    }

    if (!source) {
        source = std::make_shared<const std::string>(read_entry(archive, stat, path));
    }
    auto convert = [&] {
        if (is_metadata) {
            std::replace(path.begin(), path.end(), '\\', '/');
            return checked(engine.convert_project_metadata({path, *source}, plan));
        }
        if (is_project_settings) {
            auto  result = checked(engine.convert_project_settings_with_process(*source, plan));
            auto& edit   = result.edit;
            if (process && edit.operation != u1c::conv::EntryOperation::Remove) {
                const auto& bytes = edit.operation == u1c::conv::EntryOperation::Keep ? *source : edit.bytes;
                edit.bytes        = restore_process(bytes, *process, result.kernel_process_keys);
                edit.operation    = u1c::conv::EntryOperation::Replace;
            }
            if (report) {
                auto details = nlohmann::json::parse(result.report_json, nullptr, false);
                if (process && details.is_object()) {
                    details["process_preset"]["print_settings_id"] = process->preset_name;
                }
                std::scoped_lock lock(report->mutex);
                report->project = std::move(details);
            }
            return std::move(edit);
        }
        if (is_model_settings) {
            return checked(engine.convert_model_settings(*source, plan));
        }
        return checked(engine.convert_model({path, *source}, plan));
    };
    auto edit = convert();
    for (const auto& warning : edit.warnings) {
        BOOST_LOG_TRIVIAL(warning) << "U1 conversion " << path << ": " << warning;
    }
    if (report && !edit.warnings.empty()) {
        std::scoped_lock lock(report->mutex);
        report->warnings.try_emplace(stat.m_file_index, std::move(edit.warnings));
    }
    switch (edit.operation) {
    case u1c::conv::EntryOperation::Keep: return {std::move(source)};
    case u1c::conv::EntryOperation::Replace: return {std::make_shared<const std::string>(std::move(edit.bytes))};
    case u1c::conv::EntryOperation::Remove:
        if (is_metadata) {
            return {{}, true};
        }
        break;
    }
    throw std::runtime_error("Unexpected U1 conversion operation for " + path);
}

} // namespace

U1ProcessSnapshot capture_u1_process(const PresetBundle& bundle, const AppConfig& app_config)
{
    const Preset* target = select_u1_printer(bundle.printers);
    if (!target) {
        return {};
    }
    const auto*   nozzles = target->config.option<ConfigOptionFloats>("nozzle_diameter");
    const Preset* system  = nullptr;
    for (const Preset& candidate : bundle.printers) {
        const auto* model    = candidate.config.option<ConfigOptionString>("printer_model");
        const auto* diameter = candidate.config.option<ConfigOptionFloats>("nozzle_diameter");
        if (candidate.is_system && model && model->value == "Snapmaker U1" && nozzles && !nozzles->values.empty() && diameter &&
            !diameter->values.empty() &&
            std::all_of(nozzles->values.begin(), nozzles->values.end(), [&](double value) { return value == diameter->values.front(); }) &&
            (!system || candidate.name < system->name)) {
            system = &candidate;
        }
    }
    const auto* default_profile = system ? system->config.option<ConfigOptionString>("default_print_profile") : nullptr;
    if (!default_profile) {
        return {};
    }

    const Preset* default_process = bundle.prints.find_preset2(default_profile->value, false);
    if (!default_process || !default_process->is_system) {
        return {};
    }
    const auto target_profile     = bundle.printers.get_preset_with_vendor_profile(*target);
    auto       compatible_process = [&](const Preset* preset) {
        return preset && !preset->is_default && !preset->is_external && !preset->is_project_embedded &&
               is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(*preset), target_profile);
    };

    const bool    current_target = target == &bundle.printers.get_edited_preset();
    const Preset* process        = current_target ? bundle.prints.find_preset(bundle.prints.get_selected_preset_name(), false) : nullptr;
    if (!compatible_process(process) && (current_target || app_config.get_bool("remember_printer_config"))) {
        const auto saved = app_config.get_printer_setting(target->name, PRESET_PRINT_NAME);
        process          = bundle.prints.find_preset2(saved, false);
    }
    if (!compatible_process(process)) {
        process = default_process;
    }
    if (!compatible_process(process)) {
        return {};
    }

    U1ProcessSnapshot snapshot;
    snapshot.machine_id    = system->name;
    snapshot.system_preset = default_process->name;
    snapshot.preset_name   = process->name;
    snapshot.inherits      = process->is_system ? std::string() : process->inherits();
    snapshot.config        = process->config;
    const Preset* parent   = process->is_system ? bundle.prints.find_preset2(process->name, false) :
                                                  bundle.prints.get_preset_parent(*process);
    if (parent) {
        snapshot.parent_config = parent->config;
    }
    return snapshot;
}

U1EntryConversionContext::U1EntryConversionContext(std::string_view archive_path, const U1ProcessSnapshot* process)
    : m_archive_path(archive_path)
    , m_process(process && !process->system_preset.empty() ? std::optional<U1ProcessSnapshot>(*process) : std::nullopt)
    , m_previous(std::exchange(current_context, this))
{}

U1EntryConversionContext::~U1EntryConversionContext() { current_context = m_previous; }

std::string format_u1_conversion_report(const std::string& report)
{
    auto j = nlohmann::json::parse(report, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
#ifndef NDEBUG
        return report;
#else
        return _u8L("Unable to display the conversion report.");
#endif
    }

    auto str = [](const nlohmann::json& o, const char* key) -> std::string {
        if (!o.is_object() || !o.contains(key) || o[key].is_null()) {
            return "-";
        }
        return o[key].is_string() ? o[key].get<std::string>() : o[key].dump();
    };

    std::string text;
    if (j.contains("machine")) {
        const auto& m = j["machine"];
        text += _u8L("Printer") + ": " + str(m, "source_printer") + " -> " + str(m, "selected") + "\n";
        // Older reports only contain the nozzle detected in the source project.
        text += _u8L("Nozzle diameter") + ": " + str(m, m.contains("target_nozzle") ? "target_nozzle" : "detected_nozzle") + "\n";
    }
    if (j.contains("filament_slots") && j["filament_slots"].is_array() && !j["filament_slots"].empty()) {
        text += "\n" + _u8L("Filament mapping") + ":\n";
        for (const auto& s : j["filament_slots"]) {
            int slot = s.contains("output_slot") && s["output_slot"].is_number_integer() ? s["output_slot"].get<int>() + 1 : 0;
            text += "  " + std::to_string(slot) + ". " + str(s, "source_name") + " (" + str(s, "source_type") + ") -> " + str(s, "preset") +
                    "\n";
        }
    }

    if (j.contains("process_preset")) {
        const auto& p = j["process_preset"];
        text += "\n" + _u8L("Process preset") + ": " + str(p, "source") + " -> " + str(p, "print_settings_id") + "\n";
    }
    if (j.contains("craft") && j["craft"].contains("total")) {
        text += Slic3r::format(_u8L("Migrated process settings: %s"), str(j["craft"], "total")) + "\n";
    }

#ifndef NDEBUG
    const size_t n_warn = j.contains("warnings") && j["warnings"].is_array() ? j["warnings"].size() : 0;
    text += "\n" + Slic3r::format(_u8L("Warnings (%d)"), n_warn) + ":\n";
    if (n_warn == 0) {
        text += "  " + _u8L("None") + "\n";
    } else {
        for (const auto& w : j["warnings"]) {
            text += "  - " + (w.is_string() ? w.get<std::string>() : w.dump()) + "\n";
        }
    }
#endif
    return text;
}

std::optional<U1ConversionReport> U1EntryConversionContext::completed_report() const
{
    if (!m_project_converted || !m_report) {
        return std::nullopt;
    }

    std::scoped_lock lock(m_report->mutex);
    auto             details = m_report->project;
    if (!details.is_object()) {
        return U1ConversionReport{};
    }

    auto& warnings = details["warnings"];
    warnings       = nlohmann::json::array();
    for (const auto& entry : m_report->warnings) {
        for (const auto& warning : entry.second) {
            warnings.push_back(warning);
        }
    }
    return U1ConversionReport{details.dump(), warnings.size()};
}

void U1EntryConversionContext::mark_project_converted(std::string_view archive_path) noexcept
{
    if (current_context && std::string_view(current_context->m_archive_path) == archive_path) {
        current_context->m_project_converted = true;
    }
}

U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path)
{
    auto* context = current_context && std::string_view(current_context->m_archive_path) == archive_path ? current_context : nullptr;
    std::optional<U1ProcessSnapshot> process;
    if (context) {
        process = std::exchange(context->m_process, std::nullopt);
    }
    U1EntryReader reader;
    if (mz_zip_reader_locate_file(&archive, PROJECT_SETTINGS, nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE) < 0) {
        return reader;
    }

    SourceEntries source{archive, reader.source_entries};
    try {
        static const Library library;
        if (!library.engine) {
            return reader;
        }
        if (!root_path.empty() && root_path.front() == '/') {
            root_path.erase(0, 1);
        }

        const auto count = mz_zip_reader_get_num_files(&archive);
        for (mz_uint index = 0; index < count; ++index) {
            const auto name = entry_name(archive, index);
            if (boost::algorithm::istarts_with(name, "_xmlsignatures/")) {
                BOOST_LOG_TRIVIAL(info) << "Using standard 3MF import for project with " << name;
                return reader;
            }
        }

        auto*                  engine           = library.engine;
        const std::string_view root_model       = source.read(root_path);
        const std::string_view project_settings = source.read(PROJECT_SETTINGS);
        if (checked(engine->probe_project(root_model, project_settings)).is_snapmaker()) {
            return reader;
        }

        std::optional<std::string_view> model_settings;
        if (mz_zip_reader_locate_file(&archive, MODEL_SETTINGS, nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE) >= 0) {
            model_settings = source.read(MODEL_SETTINGS);
        }
        const u1c::conv::ProjectInput input{project_settings, model_settings, {root_path, root_model}, [&source](std::string_view path) {
                                                return source.read_model(path);
                                            }};
        nlohmann::json options{{"conversion_mode", "modified"}};
        if (process) {
            options["machine_id"]     = process->machine_id;
            options["process_preset"] = process->system_preset;
            options["process_config"] = process_values(process->config);
        }
        auto plan = checked(engine->prepare_entry_conversion(input, options.dump()));

        auto report    = context ? std::make_shared<U1EntryReportCollector>() : nullptr;
        reader.convert = [engine, root_path = std::move(root_path), plan = std::move(plan), saved_process = std::move(process),
                          report](mz_zip_archive& source_archive, const mz_zip_archive_file_stat& stat, U1EntryBytes source_bytes,
                                  U1EntryKind kind) {
            try {
                return read_converted_entry(*engine, plan, root_path, source_archive, stat, std::move(source_bytes), kind, saved_process,
                                            report.get());
            } catch (const std::exception& failure) {
                throw U1EntryConversionError("U1 conversion failed for " + std::string(stat.m_filename) + ": " + failure.what());
            }
        };
        if (context) {
            context->m_report = std::move(report);
        }
    } catch (const std::exception& failure) {
        BOOST_LOG_TRIVIAL(warning) << "Could not prepare U1 entry conversion; using standard 3MF import: " << failure.what();
    }
    return reader;
}

} // namespace Slic3r
