#include "U1EntryConversion.hpp"

#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <boost/algorithm/string/predicate.hpp>
#include <boost/log/trivial.hpp>

#include "libslic3r/utils.hpp"
#include "u1c/threemf_engine.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace Slic3r {
namespace {

constexpr const char* PROJECT_SETTINGS = "Metadata/project_settings.config";
constexpr const char* MODEL_SETTINGS   = "Metadata/model_settings.config";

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

U1EntryRead read_converted_entry(u1c::ThreemfEngine&                   engine,
                                 const u1c::conv::EntryConversionPlan& plan,
                                 const std::string&                    root_path,
                                 mz_zip_archive&                       archive,
                                 const mz_zip_archive_file_stat&       stat,
                                 U1EntryBytes                          source,
                                 U1EntryKind                           kind)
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
            return engine.convert_project_metadata({path, *source}, plan);
        }
        if (is_project_settings) {
            return engine.convert_project_settings(*source, plan);
        }
        if (is_model_settings) {
            return engine.convert_model_settings(*source, plan);
        }
        return engine.convert_model({path, *source}, plan);
    };
    auto edit = checked(convert());
    for (const auto& warning : edit.warnings) {
        BOOST_LOG_TRIVIAL(warning) << "U1 conversion " << path << ": " << warning;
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

U1EntryReader prepare_u1_entry_reader(mz_zip_archive& archive, std::string root_path)
{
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
        auto                          plan = checked(engine->prepare_entry_conversion(input, R"({"conversion_mode":"modified"})"));

        reader.convert = [engine, root_path = std::move(root_path), plan = std::move(plan)](mz_zip_archive&                 source_archive,
                                                                                            const mz_zip_archive_file_stat& stat,
                                                                                            U1EntryBytes source_bytes, U1EntryKind kind) {
            try {
                return read_converted_entry(*engine, plan, root_path, source_archive, stat, std::move(source_bytes), kind);
            } catch (const std::exception& failure) {
                throw U1EntryConversionError("U1 conversion failed for " + std::string(stat.m_filename) + ": " + failure.what());
            }
        };
    } catch (const std::exception& failure) {
        BOOST_LOG_TRIVIAL(warning) << "Could not prepare U1 entry conversion; using standard 3MF import: " << failure.what();
    }
    return reader;
}

} // namespace Slic3r
