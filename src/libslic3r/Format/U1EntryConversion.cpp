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
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/format.hpp"
#include "libslic3r/utils.hpp"
#include "u1c/threemf_engine.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace Slic3r {

struct U1PresetSnapshot
{
    struct Printer
    {
        std::string    preset_name;
        std::string    inherits;
        nlohmann::json values;
        std::string    differences;
        std::string    target_nozzle;
    };

    struct Process
    {
        std::string                             system_preset;
        std::string                             preset_name;
        std::string                             inherits;
        nlohmann::json                          values;
        nlohmann::json                          parent_values;
        std::optional<std::string>              compatible_printers_condition;
        std::optional<std::vector<std::string>> compatible_printers;
    };

    std::string            machine_id;
    Printer                printer;
    std::optional<Process> process;
};

// Key warnings by ZIP index so parallel model reads do not affect report order.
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

namespace fs = std::filesystem;

std::string error_code_name(u1c::ErrorCode value)
{
    switch (value) {
    case u1c::ErrorCode::InvalidOptionType: return "InvalidOptionType";
    case u1c::ErrorCode::InvalidOptionValue: return "InvalidOptionValue";
    case u1c::ErrorCode::UnknownOption: return "UnknownOption";
    case u1c::ErrorCode::ConflictingOptions: return "ConflictingOptions";
    case u1c::ErrorCode::RequiredArgumentMissing: return "RequiredArgumentMissing";
    case u1c::ErrorCode::InvalidInputPath: return "InvalidInputPath";
    case u1c::ErrorCode::InvalidOutputPath: return "InvalidOutputPath";
    case u1c::ErrorCode::UnknownMachine: return "UnknownMachine";
    case u1c::ErrorCode::UnknownProcessPreset: return "UnknownProcessPreset";
    case u1c::ErrorCode::IncompatibleProcessPreset: return "IncompatibleProcessPreset";
    case u1c::ErrorCode::UnknownFilamentPreset: return "UnknownFilamentPreset";
    case u1c::ErrorCode::IncompatibleFilamentPreset: return "IncompatibleFilamentPreset";
    case u1c::ErrorCode::NoCompatibleFilamentPreset: return "NoCompatibleFilamentPreset";
    case u1c::ErrorCode::InvalidFilamentAssignment: return "InvalidFilamentAssignment";
    case u1c::ErrorCode::InvalidSession: return "InvalidSession";
    case u1c::ErrorCode::InputFileNotFound: return "InputFileNotFound";
    case u1c::ErrorCode::InputReadFailed: return "InputReadFailed";
    case u1c::ErrorCode::OutputWriteFailed: return "OutputWriteFailed";
    case u1c::ErrorCode::ArchiveCreationFailed: return "ArchiveCreationFailed";
    case u1c::ErrorCode::NotInitialized: return "NotInitialized";
    case u1c::ErrorCode::InvalidAssetConfiguration: return "InvalidAssetConfiguration";
    case u1c::ErrorCode::RequiredAssetMissing: return "RequiredAssetMissing";
    case u1c::ErrorCode::RequiredAssetReadFailed: return "RequiredAssetReadFailed";
    case u1c::ErrorCode::RequiredAssetInvalid: return "RequiredAssetInvalid";
    case u1c::ErrorCode::RequiredMachinePresetMissing: return "RequiredMachinePresetMissing";
    case u1c::ErrorCode::RequiredProcessPresetMissing: return "RequiredProcessPresetMissing";
    case u1c::ErrorCode::Invalid3mfArchive: return "Invalid3mfArchive";
    case u1c::ErrorCode::Duplicate3mfEntry: return "Duplicate3mfEntry";
    case u1c::ErrorCode::Required3mfEntryMissing: return "Required3mfEntryMissing";
    case u1c::ErrorCode::Invalid3mfReference: return "Invalid3mfReference";
    case u1c::ErrorCode::Cyclic3mfReference: return "Cyclic3mfReference";
    case u1c::ErrorCode::MalformedInput: return "MalformedInput";
    case u1c::ErrorCode::UnsupportedInputVersion: return "UnsupportedInputVersion";
    case u1c::ErrorCode::UnsupportedInputFeature: return "UnsupportedInputFeature";
    case u1c::ErrorCode::InvalidGeometry: return "InvalidGeometry";
    case u1c::ErrorCode::InvalidTransform: return "InvalidTransform";
    case u1c::ErrorCode::EmptyModel: return "EmptyModel";
    case u1c::ErrorCode::InvalidSceneStructure: return "InvalidSceneStructure";
    case u1c::ErrorCode::SceneLimitExceeded: return "SceneLimitExceeded";
    case u1c::ErrorCode::UnrecognizedFilamentConfiguration: return "UnrecognizedFilamentConfiguration";
    case u1c::ErrorCode::InvariantViolation: return "InvariantViolation";
    case u1c::ErrorCode::UnexpectedException: return "UnexpectedException";
    case u1c::ErrorCode::UnknownException: return "UnknownException";
    }
    return "UnknownErrorCode(" + std::to_string(static_cast<int>(value)) + ")";
}

/** @return The symbolic name, retaining the numeric value for unknown enumerators. */
std::string error_kind_name(u1c::ErrKind value)
{
    switch (value) {
    case u1c::ErrKind::InvalidArgument: return "InvalidArgument";
    case u1c::ErrKind::Session: return "Session";
    case u1c::ErrKind::Threemf: return "Threemf";
    case u1c::ErrKind::Parse: return "Parse";
    case u1c::ErrKind::NotFound: return "NotFound";
    case u1c::ErrKind::Init: return "Init";
    case u1c::ErrKind::Io: return "Io";
    case u1c::ErrKind::Internal: return "Internal";
    }
    return "UnknownErrKind(" + std::to_string(static_cast<int>(value)) + ")";
}

const char* file_error_message(u1c::ErrorCode code) noexcept
{
    using u1c::ErrorCode;
    switch (code) {
    case ErrorCode::InvalidInputPath: return L("The source file path is invalid.");
    case ErrorCode::InputFileNotFound: return L("The source file was not found.");
    case ErrorCode::InputReadFailed: return L("The source file could not be read.");
    case ErrorCode::Invalid3mfArchive: return L("The 3MF file is damaged or invalid.");
    case ErrorCode::Duplicate3mfEntry: return L("The 3MF file contains duplicate entries.");
    case ErrorCode::Required3mfEntryMissing: return L("The 3MF file is missing required content.");
    case ErrorCode::Invalid3mfReference: return L("The 3MF file contains invalid model references.");
    case ErrorCode::Cyclic3mfReference: return L("The 3MF file contains circular model references.");
    case ErrorCode::MalformedInput: return L("The source file contains invalid data.");
    case ErrorCode::UnsupportedInputVersion: return L("This file format version is not supported.");
    case ErrorCode::UnsupportedInputFeature: return L("The source file contains unsupported data or features.");
    case ErrorCode::InvalidGeometry: return L("The model contains invalid geometry.");
    case ErrorCode::InvalidTransform: return L("The model contains invalid position, rotation, or scale data.");
    case ErrorCode::EmptyModel: return L("The file contains no valid model geometry.");
    case ErrorCode::InvalidSceneStructure: return L("The model hierarchy is invalid.");
    case ErrorCode::SceneLimitExceeded: return L("The model nesting depth or instance count exceeds the supported limit.");
    case ErrorCode::UnrecognizedFilamentConfiguration: return L("The project filament configuration could not be recognized.");
    default: return nullptr;
    }
}

bool contains_preset_files(const fs::path& directory)
{
    std::error_code error;
    for (fs::directory_iterator it(directory, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() == ".json" && it->is_regular_file(error)) {
            return true;
        }
        if (error) {
            return false;
        }
    }
    return false;
}

fs::path installed_preset_directory()
{
    if (data_dir().empty()) {
        return {};
    }
    const auto root = fs::absolute(fs::u8path(data_dir()) / PRESET_SYSTEM_DIR / PresetBundle::SM_BUNDLE);
    for (const char* category : {PRESET_PRINTER_NAME, PRESET_PRINT_NAME, PRESET_FILAMENT_NAME}) {
        if (!contains_preset_files(root / category)) {
            return {};
        }
    }
    return root;
}

struct PresetGeneration
{
    u1c::ThreemfEngine&               engine;
    fs::path                          installed;
    std::optional<fs::file_time_type> revision;
};

struct Library
{
#ifdef _WIN32
    HMODULE module = nullptr;
#else
    void* module = nullptr;
#endif
    u1c::ThreemfEngine*                     engine = nullptr;
    const fs::path                          assets = fs::u8path(resources_dir()) / "u1c";
    std::mutex                              preset_mutex;
    std::shared_ptr<const PresetGeneration> presets;

    Library()
    {
#ifdef _WIN32
        module            = LoadLibraryW((assets / "3mf_engine.dll").c_str());
        const auto symbol = [this](const char* name) { return module ? GetProcAddress(module, name) : nullptr; };
#else
#ifdef __APPLE__
        const auto resources = assets.parent_path();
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
        const auto make = reinterpret_cast<decltype(&u1c_make_threemf_engine)>(symbol("u1c_make_threemf_engine"));
        engine          = make ? make() : nullptr;
        if (!engine) {
            BOOST_LOG_TRIVIAL(warning) << "U1 entry conversion library is unavailable";
        }
    }

    std::shared_ptr<const PresetGeneration> acquire_presets(bool bundled_only = false)
    {
        std::lock_guard<std::mutex> lock(preset_mutex);
        // Keep the kernel's shared preset tables alive through all active entry plans.
        if (presets.use_count() > 1) {
            return presets;
        }

        const auto      bundled   = assets / "presets" / "snapmaker";
        auto            installed = bundled_only ? fs::path{} : installed_preset_directory();
        const auto      marker    = installed.empty() ? bundled / ".preset-revision" :
                                                        installed.parent_path() / (installed.filename().u8string() + ".json");
        std::error_code error;
        const auto      time       = fs::last_write_time(marker, error);
        const auto      revision   = error ? std::nullopt : std::optional{time};
        const auto      initialize = [this](const fs::path& directory) {
            if (auto result = engine->init(assets.u8string(), directory.u8string()); !result) {
                throw U1EntryConversionError(result.error().message(), result.error().code());
            }
        };

        if (presets && presets->installed == installed) {
            if (presets->revision == revision && (revision || installed.empty())) {
                return presets;
            }
            // The kernel invalidates its tables when the init path changes.
            initialize(installed.empty() ? fs::absolute(bundled) : fs::path{});
            presets.reset();
        }
        auto next = std::make_shared<const PresetGeneration>(PresetGeneration{*engine, std::move(installed), revision});
        initialize(next->installed);
        BOOST_LOG_TRIVIAL(info) << "U1 entry conversion is using Snapmaker presets from "
                                << (next->installed.empty() ? bundled : next->installed).u8string();
        presets = std::move(next);
        return presets;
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
        throw U1EntryConversionError("could not read source 3MF entry name", u1c::ErrorCode::Invalid3mfArchive);
    std::string name(length, '\0');
    if (mz_zip_reader_get_filename(&archive, index, name.data(), length) != length)
        throw U1EntryConversionError("could not read source 3MF entry name", u1c::ErrorCode::Invalid3mfArchive);
    name.pop_back();
    if (name.find('\0') != std::string::npos)
        throw U1EntryConversionError("3MF entry name contains a null character", u1c::ErrorCode::Invalid3mfArchive);
    return name;
}

std::string read_entry(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat, std::string_view path)
{
    if (stat.m_uncomp_size > std::string{}.max_size()) {
        throw U1EntryConversionError("3MF entry is too large: " + std::string(path), u1c::ErrorCode::UnsupportedInputFeature);
    }
    std::string bytes(static_cast<size_t>(stat.m_uncomp_size), '\0');
    if (!mz_zip_reader_extract_to_mem(&archive, stat.m_file_index, bytes.data(), bytes.size(), 0)) {
        throw U1EntryConversionError("could not read 3MF entry " + std::string(path), u1c::ErrorCode::InputReadFailed);
    }
    return bytes;
}

// Cache entries read during probing and planning so the importer can reuse them.
struct SourceEntries
{
    mz_zip_archive& archive;
    U1EntryCache&   cache;

    const std::string& read(std::string_view path)
    {
        const std::string name(path);
        const int         index = mz_zip_reader_locate_file(&archive, name.c_str(), nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE);
        if (index < 0) {
            throw U1EntryConversionError("could not locate 3MF entry " + name, u1c::ErrorCode::Required3mfEntryMissing);
        }
        if (const auto found = cache.find(index); found != cache.end()) {
            return *found->second;
        }

        mz_zip_archive_file_stat stat{};
        if (!mz_zip_reader_file_stat(&archive, index, &stat)) {
            throw U1EntryConversionError("could not read 3MF entry information for " + name, u1c::ErrorCode::InputReadFailed);
        }
        auto bytes = std::make_shared<const std::string>(read_entry(archive, stat, path));
        return *cache.emplace(stat.m_file_index, std::move(bytes)).first->second;
    }

    u1c::Result<std::string_view> read_model(std::string_view path)
    {
        try {
            return std::string_view(read(path));
        } catch (const U1EntryConversionError& failure) {
            return u1c::fail(failure.code().value_or(u1c::ErrorCode::InputReadFailed), failure.what());
        }
    }
};

template<class T> T checked(u1c::Result<T> result)
{
    if (!result) {
        throw U1EntryConversionError(result.error().message(), result.error().code());
    }
    return std::move(result).value();
}

const Preset* select_u1_printer(const PresetCollection& printers)
{
    auto is_u1 = [](const Preset& preset) {
        const auto* model = preset.config.option<ConfigOptionString>("printer_model");
        return model && model->value == "Snapmaker U1";
    };
    // The preset dialog may leave the edited copy unchanged until reset.
    const Preset* current = printers.find_preset2(printers.get_selected_preset_name(), false);
    if (current && is_u1(*current)) {
        return current;
    }
    // Prefer the installed default variant when no U1 is currently selected.
    const Preset* fallback = printers.find_preset2("Snapmaker U1 (0.4 nozzle)", false);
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
nlohmann::json preset_value(const ConfigOption& option)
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
            values[key] = preset_value(*option);
        }
    }
    return values;
}

/** @brief Restores printer-owned values and differences in the final preset group. */
void restore_printer(nlohmann::json& config, const U1PresetSnapshot::Printer& printer)
{
    config.update(printer.values);
    config["different_settings_to_system"].back() = printer.differences;
    config["inherits_group"].back()               = printer.inherits;
    config["printer_settings_id"]                 = printer.preset_name;
}

/** @brief Preserves kernel-applied keys and recalculates preset differences after restoring saved process values. */
void restore_process(nlohmann::json& config, const U1PresetSnapshot::Process& process, const std::vector<std::string>& kernel_keys)
{
    const auto& values = process.values;
    const auto& parent = process.parent_values;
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
    if (process.compatible_printers_condition) {
        config["compatible_machine_expression_group"][0] = *process.compatible_printers_condition;
    }
    if (process.compatible_printers) {
        config["print_compatible_printers"] = *process.compatible_printers;
    }
}

/** @return Converted settings with local printer and compatible saved process metadata. */
std::string restore_presets(std::string_view bytes, const U1PresetSnapshot& presets, const std::vector<std::string>& kernel_keys)
{
    auto config = nlohmann::json::parse(bytes);
    if (!config.is_object() || !config.contains("filament_colour") || !config["filament_colour"].is_array() ||
        config["filament_colour"].empty()) {
        throw std::runtime_error("Converted project has invalid preset metadata");
    }

    // Preset groups contain the process, one entry per filament, and the printer.
    const size_t count = config["filament_colour"].size() + 2;
    for (const char* key : {"different_settings_to_system", "inherits_group", "compatible_machine_expression_group"}) {
        if (!config.contains(key)) {
            config[key] = nlohmann::json::array();
        }
        auto& group = config[key];
        if (!group.is_array() || group.size() > count ||
            !std::all_of(group.begin(), group.end(), [](const auto& value) { return value.is_string(); })) {
            throw std::runtime_error("Converted project has invalid preset groups");
        }
        while (group.size() < count) {
            group.push_back("");
        }
    }

    restore_printer(config, presets.printer);
    if (presets.process) {
        restore_process(config, *presets.process, kernel_keys);
    }
    return config.dump();
}

/** @brief Dispatches one ZIP entry to the kernel and merges local presets into project settings. */
U1EntryRead read_converted_entry(u1c::ThreemfEngine&                   engine,
                                 const u1c::conv::EntryConversionPlan& plan,
                                 const std::string&                    root_path,
                                 std::string&                          path,
                                 mz_zip_archive&                       archive,
                                 const mz_zip_archive_file_stat&       stat,
                                 U1EntryBytes                          source,
                                 U1EntryKind                           kind,
                                 const U1PresetSnapshot*               presets,
                                 U1EntryReportCollector*               report)
{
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
            if (presets && edit.operation != u1c::conv::EntryOperation::Remove) {
                const auto& bytes = edit.operation == u1c::conv::EntryOperation::Keep ? *source : edit.bytes;
                edit.bytes        = restore_presets(bytes, *presets, result.kernel_process_keys);
                edit.operation    = u1c::conv::EntryOperation::Replace;
            }
            if (report) {
                auto details = nlohmann::json::parse(result.report_json, nullptr, false);
                if (presets && details.is_object()) {
                    details["machine"]["preserved_preset"] = presets->printer.preset_name;
                    details["machine"]["target_nozzle"]    = presets->printer.target_nozzle;
                    if (presets->process) {
                        details["process_preset"]["print_settings_id"] = presets->process->preset_name;
                    }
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

/** @return The stored preset against which project differences are calculated. */
const Preset* preset_baseline(const PresetCollection& collection, const Preset& preset)
{ return preset.is_system ? collection.find_preset2(preset.name, false) : collection.get_preset_parent(preset); }

/** @return Serialized printer fields and their differences against the stored baseline. */
U1PresetSnapshot::Printer snapshot_printer(const PresetCollection& collection, const Preset& preset)
{
    U1PresetSnapshot::Printer snapshot;
    snapshot.preset_name   = preset.name;
    snapshot.inherits      = preset.is_system ? std::string() : preset.inherits();
    snapshot.values        = nlohmann::json::object();
    snapshot.target_nozzle = preset.config.opt_serialize("nozzle_diameter");

    const Preset*            parent = preset_baseline(collection, preset);
    std::vector<std::string> changed;
    for (const std::string& key : Preset::printer_options()) {
        if (key == "inherits" || key == "printer_settings_id" || key == "host_type" || key == "bbl_use_printhost" ||
            boost::algorithm::starts_with(key, "print_host") || boost::algorithm::starts_with(key, "printhost")) {
            continue;
        }
        const auto* option = preset.config.option(key);
        if (!option) {
            continue;
        }

        if (key == "bed_custom_texture" || key == "bed_custom_model") {
            snapshot.values[key] = option->serialize();
        } else {
            snapshot.values[key] = preset_value(*option);
        }
        const auto* baseline = parent ? parent->config.option(key) : nullptr;
        if (!baseline || option->serialize() != baseline->serialize()) {
            changed.push_back(key);
        }
    }
    snapshot.differences = escape_strings_cstyle(changed);
    return snapshot;
}

/** @return Serialized process fields, compatibility, and baseline values for the final merge. */
U1PresetSnapshot::Process snapshot_process(const PresetCollection& collection, const Preset& preset, const std::string& system_preset)
{
    U1PresetSnapshot::Process snapshot;
    snapshot.system_preset = system_preset;
    snapshot.preset_name   = preset.name;
    snapshot.inherits      = preset.is_system ? std::string() : preset.inherits();
    snapshot.values        = process_values(preset.config);
    const Preset* parent   = preset_baseline(collection, preset);
    snapshot.parent_values = parent ? process_values(parent->config) : nlohmann::json::object();

    if (const auto* condition = preset.config.option<ConfigOptionString>("compatible_printers_condition")) {
        snapshot.compatible_printers_condition = condition->value;
    }
    if (const auto* printers = preset.config.option<ConfigOptionStrings>("compatible_printers")) {
        snapshot.compatible_printers = printers->values;
    }
    return snapshot;
}

} // namespace

U1EntryConversionError::U1EntryConversionError(std::string message, u1c::ErrorCode code)
    : std::runtime_error(message), m_code(code)
{}

U1EntryConversionError::U1EntryConversionError(std::string prefix, const std::exception& failure, std::string_view kernel_version)
    : std::runtime_error(std::move(prefix) + failure.what()), m_kernel_version(kernel_version)
{
    if (const auto* conversion_error = dynamic_cast<const U1EntryConversionError*>(&failure)) {
        m_code = conversion_error->m_code;
    }
}

std::string U1EntryConversionError::user_message() const
{
    const auto* message = file_error_message(m_code.value_or(u1c::ErrorCode::UnexpectedException));
    return message ? I18N::translate(message) : _u8L("Internal error.");
}

std::string U1EntryConversionError::diagnostic() const
{
    const auto  code     = m_code.value_or(u1c::ErrorCode::UnexpectedException);
    const char* category = file_error_message(code) ? "File" : "Internal";
    std::string details  = std::string("category=") + category + "\ncode=" + error_code_name(code) +
                           ", kind=" + error_kind_name(u1c::error_kind(code)) + "\nmessage=" + what() +
                           "\nkernel_version=" + (m_kernel_version.empty() ? "unavailable" : m_kernel_version);
    if (m_code) {
        details += "\nkernel_error_code=" + std::to_string(static_cast<int>(code));
    }
    return details;
}

std::shared_ptr<const U1PresetSnapshot> capture_u1_presets(const PresetBundle& bundle, const AppConfig& app_config)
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
    if (!system) {
        return {};
    }

    auto snapshot        = std::make_shared<U1PresetSnapshot>();
    snapshot->machine_id = system->name;
    snapshot->printer    = snapshot_printer(bundle.printers, *target);

    const auto*   default_profile = system->config.option<ConfigOptionString>("default_print_profile");
    const Preset* default_process = default_profile ? bundle.prints.find_preset2(default_profile->value, false) : nullptr;
    if (!default_process || !default_process->is_system) {
        return snapshot;
    }
    const auto target_profile     = bundle.printers.get_preset_with_vendor_profile(*target);
    auto       compatible_process = [&](const Preset* preset) {
        return preset && !preset->is_default && !preset->is_external && !preset->is_project_embedded &&
               is_compatible_with_printer(bundle.prints.get_preset_with_vendor_profile(*preset), target_profile);
    };

    const bool    current_target = target->name == bundle.printers.get_selected_preset_name();
    const Preset* process        = current_target ? bundle.prints.find_preset2(bundle.prints.get_selected_preset_name(), false) : nullptr;
    if (!compatible_process(process) && (current_target || app_config.get_bool("remember_printer_config"))) {
        const auto saved = app_config.get_printer_setting(target->name, PRESET_PRINT_NAME);
        process          = bundle.prints.find_preset2(saved, false);
    }
    if (!compatible_process(process)) {
        process = default_process;
    }
    if (compatible_process(process)) {
        snapshot->process = snapshot_process(bundle.prints, *process, default_process->name);
    }
    return snapshot;
}

bool register_u1_printer_variant(PresetBundle& bundle, AppConfig& app_config, const std::string& machine_id)
{
    if (machine_id.empty()) {
        return false;
    }
    const Preset* preset = bundle.printers.find_preset2(machine_id, false);
    if (!preset || !preset->is_system) {
        BOOST_LOG_TRIVIAL(warning) << "Could not register the target U1 printer preset: " << machine_id;
        return false;
    }

    const auto* model   = preset->config.option<ConfigOptionString>("printer_model");
    const auto* variant = preset->config.option<ConfigOptionString>("printer_variant");
    const auto  vendor  = preset->vendor ? preset->vendor->id : std::string(PresetBundle::SM_BUNDLE);
    if (!model || model->value != "Snapmaker U1" || !variant || variant->value.empty() ||
        app_config.get_variant(vendor, model->value, variant->value)) {
        return false;
    }

    app_config.set_variant(vendor, model->value, variant->value, true);
    bundle.load_installed_printers(app_config);
    return true;
}

U1EntryConversionContext::U1EntryConversionContext(std::string_view archive_path, std::shared_ptr<const U1PresetSnapshot> presets)
    : m_archive_path(archive_path), m_presets(std::move(presets)), m_previous(std::exchange(current_context, this))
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
    const auto machine_id = details.value("machine", nlohmann::json::object()).value("selected", std::string{});
    return U1ConversionReport{details.dump(), machine_id, warnings.size()};
}

bool U1EntryConversionContext::is_bound_to(std::string_view archive_path) noexcept
{ return current_context && std::string_view(current_context->m_archive_path) == archive_path; }

void U1EntryConversionContext::mark_project_converted(std::string_view archive_path) noexcept
{
    if (is_bound_to(archive_path)) {
        current_context->m_project_converted = true;
    }
}

U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path)
{
    auto*         context = U1EntryConversionContext::is_bound_to(archive_path) ? current_context : nullptr;
    auto          presets = context ? std::move(context->m_presets) : nullptr;
    U1EntryReader reader;
    if (mz_zip_reader_locate_file(&archive, PROJECT_SETTINGS, nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE) < 0) {
        return reader;
    }

    SourceEntries source{archive, reader.source_entries};
    const char*   failure_prefix = "Could not probe 3MF for U1 conversion: ";
    std::string   kernel_version;
    try {
        static Library library;
        if (!library.engine) {
            return reader;
        }
        if (!root_path.empty() && root_path.front() == '/') {
            root_path.erase(0, 1);
        }

        // Route signed archives through standard import to preserve their signed contents.
        const auto count = mz_zip_reader_get_num_files(&archive);
        for (mz_uint index = 0; index < count; ++index) {
            const auto name = entry_name(archive, index);
            if (boost::algorithm::istarts_with(name, "_xmlsignatures/")) {
                BOOST_LOG_TRIVIAL(info) << "Using standard 3MF import for project with " << name;
                return reader;
            }
        }

        auto* engine   = library.engine;
        kernel_version = engine->version();

        const std::string_view root_model       = source.read(root_path);
        const std::string_view project_settings = source.read(PROJECT_SETTINGS);
        if (checked(engine->probe_project(root_model, project_settings)).is_snapmaker()) {
            return reader;
        }

        failure_prefix = "Could not prepare U1 entry conversion: ";
        std::optional<std::string_view> model_settings;
        if (mz_zip_reader_locate_file(&archive, MODEL_SETTINGS, nullptr, MZ_ZIP_FLAG_CASE_SENSITIVE) >= 0) {
            model_settings = source.read(MODEL_SETTINGS);
        }
        const u1c::conv::ProjectInput input{project_settings, model_settings, {root_path, root_model}, [&source](std::string_view path) {
                                                return source.read_model(path);
                                            }};
        // Apply source project changes over the saved U1 process baseline when available.
        nlohmann::json options{{"conversion_mode", "modified"}};
        if (presets) {
            options["machine_id"] = presets->machine_id;
            if (presets->process) {
                options["process_preset"] = presets->process->system_preset;
                options["process_config"] = presets->process->values;
            }
        }
        auto       preset_directory = library.acquire_presets();
        const auto options_json     = options.dump();
        auto       prepared         = engine->prepare_entry_conversion(input, options_json);
        if (!prepared && !preset_directory->installed.empty()) {
            const auto code = prepared.error().code();
            if (code == u1c::ErrorCode::RequiredMachinePresetMissing || code == u1c::ErrorCode::RequiredProcessPresetMissing ||
                code == u1c::ErrorCode::UnknownMachine || code == u1c::ErrorCode::UnknownProcessPreset ||
                code == u1c::ErrorCode::IncompatibleProcessPreset || code == u1c::ErrorCode::NoCompatibleFilamentPreset) {
                BOOST_LOG_TRIVIAL(warning) << "Installed Snapmaker presets are incomplete: " << prepared.error().message();
                preset_directory.reset();
                preset_directory = library.acquire_presets(true);
                // Active readers may still hold the installed preset tables.
                if (preset_directory->installed.empty()) {
                    prepared = engine->prepare_entry_conversion(input, options_json);
                }
            }
        }
        auto plan = checked(std::move(prepared));

        // Keep the plan and preset tables alive while the importer reads entries, including parallel submodels.
        auto report    = context ? std::make_shared<U1EntryReportCollector>() : nullptr;
        reader.convert = [preset_directory = std::move(preset_directory), root_path = std::move(root_path), plan = std::move(plan),
                          saved_presets = std::move(presets), report,
                          kernel_version](mz_zip_archive& source_archive, const mz_zip_archive_file_stat& stat, U1EntryBytes source_bytes,
                                          U1EntryKind kind) {
            std::string path;
            try {
                path = entry_name(source_archive, stat.m_file_index);
                return read_converted_entry(preset_directory->engine, plan, root_path, path, source_archive, stat, std::move(source_bytes),
                                            kind, saved_presets.get(), report.get());
            } catch (const std::exception& failure) {
                if (path.empty()) {
                    path = stat.m_filename;
                }
                throw U1EntryConversionError("U1 conversion failed for " + path + ": ", failure, kernel_version);
            }
        };
        if (context) {
            context->m_report = std::move(report);
        }
    } catch (const std::exception& failure) {
        const U1EntryConversionError error(failure_prefix, failure, kernel_version);
        if (context) {
            throw error;
        }
        BOOST_LOG_TRIVIAL(warning) << "U1 conversion is using standard 3MF import\nsource=" << archive_path << '\n' << error.diagnostic();
    }
    return reader;
}

} // namespace Slic3r
