#pragma once

#include <array>
#include <cstddef>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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
class U1EntryConversionError
{
public:
    U1EntryConversionError(std::string message, u1c::ErrorCode code, std::string_view kernel_version = {});
    U1EntryConversionError(std::string prefix, const std::exception& failure, std::string_view kernel_version);

    std::optional<u1c::ErrorCode> code() const noexcept { return m_code; }
    std::string                   user_message() const;
    std::string                   diagnostic() const;

private:
    std::string                   m_message;
    std::optional<u1c::ErrorCode> m_code;
    std::string                   m_kernel_version;
};

using U1EntryBytes = std::shared_ptr<const std::string>;

enum class U1EntryKind { ModelOrSettings, Metadata };

/** @brief Distinguishes conversion failures and removed metadata from a standard ZIP read. */
struct U1EntryRead
{
    U1EntryBytes bytes;
    bool         removed = false;
    bool         failed  = false;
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

struct U1InstanceBounds
{
    std::string                          object_id;
    std::optional<std::array<double, 5>> bounds;
};

struct U1EntryConversionState;

/** @brief Shares kernel resources and exposes the calling thread's scoped import state. */
class U1EntryConversion
{
public:
    class Session
    {
    public:
        ~Session();
        Session(const Session&)            = delete;
        Session& operator=(const Session&) = delete;

    private:
        friend class U1EntryConversion;
        explicit Session(std::shared_ptr<U1EntryConversionState> state);
        std::shared_ptr<U1EntryConversionState> m_previous;
    };

    static U1EntryConversion& instance();
    U1EntryConversion(const U1EntryConversion&)            = delete;
    U1EntryConversion& operator=(const U1EntryConversion&) = delete;

    /** @return A fresh import scope, restoring the enclosing session on destruction. */
    [[nodiscard]] Session begin_import(std::string_view archive_path, std::shared_ptr<const U1PresetSnapshot> presets = {});
    /** @return A file-loading scope, reusing only an unstarted matching project session. */
    [[nodiscard]] Session bind_file_load(std::string_view archive_path);
    /** @return A scope reusing a matching caller session, or a new session for direct importer calls. */
    [[nodiscard]] Session bind_import(std::string_view archive_path);
    bool                  is_bound_to(std::string_view archive_path) const noexcept;
    /** @brief Stores the local preset baseline before imported settings change the active selection. */
    void capture_presets(const PresetBundle& bundle, const AppConfig& app_config);
    /** @return A scope disabling conversion and restoring the enclosing import on destruction. */
    [[nodiscard]] Session suspend_import();
    /** @return Whether preparation succeeded or conversion was unnecessary; requires a matching bound import. */
    bool prepare_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path);
    /** @return Application metadata selected by the kernel. */
    std::string application() const;
    /** @brief Completes placement before project settings are converted. */
    bool finish_geometry(const std::vector<U1InstanceBounds>& instances, std::vector<std::array<double, 2>>& offsets);
    bool active() const;
    bool failed() const;
    /** @return The bound session's entry override, or a standard ZIP read when unbound. */
    U1EntryRead read_entry(mz_zip_archive&                 archive,
                           const mz_zip_archive_file_stat& stat,
                           U1EntryKind                     kind = U1EntryKind::ModelOrSettings) const;
    void        release_reader(std::string_view archive_path);
    void        mark_project_converted(std::string_view archive_path);
    void        mark_config_applied(std::string_view archive_path);
    /** @return A completed report only after the GUI applies the imported configuration. */
    std::optional<U1ConversionReport> applied_report() const;

    /** @brief Retains the first failure for the active import. */
    void                                  record_error(U1EntryConversionError error);
    std::optional<U1EntryConversionError> error() const;

    /** @return A report after the importer marks conversion complete, or an empty optional. */
    std::optional<U1ConversionReport> completed_report() const;

private:
    U1EntryConversion() = default;
    static thread_local std::shared_ptr<U1EntryConversionState> s_current;
};

} // namespace Slic3r
