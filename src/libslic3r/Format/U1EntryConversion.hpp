#pragma once

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <miniz.h>

#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {

class AppConfig;
class PresetBundle;

struct U1ProcessSnapshot
{
    std::string        machine_id;
    std::string        system_preset;
    std::string        preset_name;
    std::string        inherits;
    DynamicPrintConfig config;
    DynamicPrintConfig parent_config;
};

// An empty system preset means no compatible saved process was available.
U1ProcessSnapshot capture_u1_process(const PresetBundle& bundle, const AppConfig& app_config);

class U1EntryConversionError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

using U1EntryBytes = std::shared_ptr<const std::string>;
using U1EntryCache = std::map<mz_uint, U1EntryBytes>;

enum class U1EntryKind { ModelOrSettings, Metadata };

struct U1EntryRead
{
    U1EntryBytes bytes;
    bool         removed = false;
};

struct U1EntryReader
{
    U1EntryCache                                                                                            source_entries;
    std::function<U1EntryRead(mz_zip_archive&, const mz_zip_archive_file_stat&, U1EntryBytes, U1EntryKind)> convert;

    // An empty payload without removal leaves the entry to the standard ZIP reader.
    U1EntryRead read(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat, U1EntryKind kind = U1EntryKind::ModelOrSettings) const
    {
        const auto found  = source_entries.find(stat.m_file_index);
        auto       source = found == source_entries.end() ? U1EntryBytes{} : found->second;
        return convert ? convert(archive, stat, std::move(source), kind) : U1EntryRead{std::move(source)};
    }
};

// Binds the snapshot to one synchronous import on the calling thread.
class U1EntryConversionContext
{
public:
    U1EntryConversionContext(std::string_view archive_path, const U1ProcessSnapshot* process);
    ~U1EntryConversionContext();

    U1EntryConversionContext(const U1EntryConversionContext&)            = delete;
    U1EntryConversionContext& operator=(const U1EntryConversionContext&) = delete;

private:
    friend U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path);

    std::string                      m_archive_path;
    std::optional<U1ProcessSnapshot> m_process;
    U1EntryConversionContext*        m_previous;
};

// The reader shares prepared bytes across callers using separate ZIP handles.
U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path, std::string_view archive_path);

} // namespace Slic3r
