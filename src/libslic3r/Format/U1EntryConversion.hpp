#pragma once

#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <miniz.h>

namespace Slic3r {

class U1EntryConversionError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

using U1EntryBytes = std::shared_ptr<const std::string>;
using U1EntryCache = std::map<mz_uint, U1EntryBytes>;

struct U1EntryReader
{
    U1EntryCache                                                                                source_entries;
    std::function<U1EntryBytes(mz_zip_archive&, const mz_zip_archive_file_stat&, U1EntryBytes)> convert;

    // An empty result leaves the entry to the standard ZIP reader.
    U1EntryBytes read(mz_zip_archive& archive, const mz_zip_archive_file_stat& stat) const
    {
        const auto found  = source_entries.find(stat.m_file_index);
        auto       source = found == source_entries.end() ? U1EntryBytes{} : found->second;
        return convert ? convert(archive, stat, std::move(source)) : source;
    }
};

// The reader shares prepared bytes across callers using separate ZIP handles.
U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path);

} // namespace Slic3r
