#ifndef MINIZ_EXTENSION_HPP
#define MINIZ_EXTENSION_HPP

#include <string>
#include <miniz.h>

namespace Slic3r {

bool open_zip_reader(mz_zip_archive *zip, const std::string &fname_utf8);
bool open_zip_writer(mz_zip_archive *zip, const std::string &fname_utf8);
bool close_zip_reader(mz_zip_archive *zip);
bool close_zip_writer(mz_zip_archive *zip);

// Character set of legacy (not UTF-8) entry names for systems without a local code page, chosen by the
// UI language ("zh_CN", "zh_TW", "ja_JP", "ko_KR", ...). Empty means: do not guess.
std::string legacy_charset_for_language(const std::string &language_code);

// Decodes a zip entry name into (always valid) UTF-8. legacy_charset is only used on macOS / Linux.
std::string decode_archive_entry_path(mz_zip_archive *zip, const mz_zip_archive_file_stat &stat,
                                      const std::string &legacy_charset = std::string());

class MZ_Archive {
public:
    mz_zip_archive arch;
    
    MZ_Archive();
    
    static std::string get_errorstr(mz_zip_error mz_err);
    
    std::string get_errorstr() const
    {
        return get_errorstr(arch.m_last_error) + "!";
    }

    bool is_alive() const
    {
        return arch.m_zip_mode != MZ_ZIP_MODE_WRITING_HAS_BEEN_FINALIZED;
    }
};

} // namespace Slic3r

#endif // MINIZ_EXTENSION_HPP
