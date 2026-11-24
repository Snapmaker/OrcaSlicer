#pragma once

#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <miniz.h>

namespace u1c {
enum class ErrorCode;
}

namespace Slic3r {

class AppConfig;
class PresetBundle;

struct U1PresetSnapshot;

/** @return Saved U1 printer and compatible process settings for the import, or an empty pointer without a matching printer. */
std::shared_ptr<const U1PresetSnapshot> capture_u1_presets(const PresetBundle& bundle, const AppConfig& app_config);

/** @return Whether the target U1 variant was newly registered. */
bool register_u1_printer_variant(PresetBundle& bundle, AppConfig& app_config, const std::string& machine_id);

/** @brief Exposes a localized message and technical diagnostics for conversion failures. */
class U1EntryConversionError : public std::runtime_error
{
public:
    U1EntryConversionError(std::string message, u1c::ErrorCode code);
    U1EntryConversionError(std::string prefix, const std::exception& failure, std::string_view kernel_version);

    std::optional<u1c::ErrorCode> code() const noexcept { return m_code; }
    std::string                   user_message() const;
    std::string                   diagnostic() const;

private:
    std::optional<u1c::ErrorCode> m_code;
    std::string                  m_kernel_version;
};

using U1EntryBytes = std::shared_ptr<const std::string>;
using U1EntryCache = std::map<mz_uint, U1EntryBytes>;

enum class U1EntryKind { ModelOrSettings, Metadata };

/** @brief Supplies entry bytes or marks metadata for removal. Null bytes alone request a standard ZIP read. */
struct U1EntryRead
{
    U1EntryBytes bytes;
    bool         removed = false;
};

/** @brief Reuses source bytes cached during preparation and converts supported entries on demand. */
struct U1EntryReader
{
    U1EntryCache                                                                                            source_entries;
    std::function<U1EntryRead(mz_zip_archive&, const mz_zip_archive_file_stat&, U1EntryBytes, U1EntryKind)> convert;

    /** @return Converted or cached bytes when available, with removal indicated separately. */
    U1EntryRead read(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat, U1EntryKind kind = U1EntryKind::ModelOrSettings) const
    {
        const auto found  = source_entries.find(stat.m_file_index);
        auto       source = found == source_entries.end() ? U1EntryBytes{} : found->second;
        return convert ? convert(archive, stat, std::move(source), kind) : U1EntryRead{std::move(source)};
    }
};

/** @brief Holds conversion details and the target system printer preset ID for the GUI. */
struct U1ConversionReport
{
    std::string report_json;
    std::string machine_id;
    std::size_t warning_count = 0;
};

/** @return Localized report text for the GUI. */
std::string format_u1_conversion_report(const std::string& report);

struct U1EntryReportCollector;

/** @brief Binds the preset snapshot and report to one archive import on the calling thread. */
class U1EntryConversionContext
{
public:
    U1EntryConversionContext(std::string_view archive_path, std::shared_ptr<const U1PresetSnapshot> presets);
    ~U1EntryConversionContext();

    U1EntryConversionContext(const U1EntryConversionContext&)            = delete;
    U1EntryConversionContext& operator=(const U1EntryConversionContext&) = delete;

    /** @return A report after the importer marks conversion complete, or an empty optional. */
    std::optional<U1ConversionReport> completed_report() const;
    static bool                       is_bound_to(std::string_view archive_path) noexcept;
    static void                       mark_project_converted(std::string_view archive_path) noexcept;

private:
    friend U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path);

    std::string                            m_archive_path;
    std::shared_ptr<const U1PresetSnapshot> m_presets;
    U1EntryConversionContext*              m_previous;
    std::shared_ptr<U1EntryReportCollector> m_report;
    bool                                    m_project_converted = false;
};

/** @return A reader with a shared project plan and cached bytes. An unset callback selects standard import. */
U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path);

} // namespace Slic3r
