#include <exception>
#include <cstdint>
#include <cstring>

#include "miniz_extension.hpp"
#include "Utils.hpp"

#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/locale/encoding.hpp>
#include <boost/nowide/convert.hpp>

#if defined(_MSC_VER) || defined(__MINGW64__)
#include "boost/nowide/cstdio.hpp"
#endif

#ifdef WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include "I18N.hpp"

//! macro used to mark string used at localization,
//! return same string
#define L(s) Slic3r::I18N::translate(s)

namespace Slic3r {

namespace {
// Strict UTF-8 validation: overlong forms, surrogates and code points above U+10FFFF are rejected.
bool is_valid_utf8(const char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        const unsigned char c = (unsigned char) s[i];
        if (c < 0x80) { ++i; continue; }
        int len;
        unsigned cp;
        if ((c & 0xE0) == 0xC0) {
            len = 1; cp = c & 0x1F;
        } else if ((c & 0xF0) == 0xE0) {
            len = 2; cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            len = 3; cp = c & 0x07;
        } else {
            return false;
        }
        if (size_t(len) >= n - i)
            return false;
        for (int k = 1; k <= len; ++k) {
            const unsigned char t = (unsigned char) s[i + k];
            if ((t & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (t & 0x3F);
        }
        if ((len == 1 && cp < 0x80) || (len == 2 && cp < 0x800) || (len == 3 && cp < 0x10000))
            return false;
        if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
            return false;
        i += size_t(len) + 1;
    }
    return true;
}

// Upper byte of "version made by": 3 = Unix, 7 = Macintosh, 19 = OS X.
bool is_unix_like_host(const mz_zip_archive_file_stat &stat)
{
    const unsigned host = stat.m_version_made_by >> 8;
    return host == 3 || host == 7 || host == 19;
}

// Valid UTF-8 that contains a 3 or 4 byte sequence, i.e. a character at or above U+0800 (CJK, emoji, ...).
// Text in a double byte code page practically never forms such a sequence.
bool has_long_utf8_sequence(const std::string &raw)
{
    for (char c : raw) {
        const unsigned char b = (unsigned char) c;
        if (b >= 0xE0 && b <= 0xF4)
            return true;
    }
    return false;
}

// Every non-ASCII byte pair is a regular double byte character of GBK / Big5 (both bytes at least 0xA1).
bool reads_as_double_byte_text(const std::string &raw)
{
    for (size_t i = 0; i < raw.size();) {
        const unsigned char lead = (unsigned char) raw[i];
        if (lead < 0x80) { ++i; continue; }
        if (i + 1 >= raw.size() || lead < 0xA1 || (unsigned char) raw[i + 1] < 0xA1)
            return false;
        i += 2;
    }
    return true;
}

// Decodes with an explicitly named character set (GBK, Big5, ...).
// Returns an empty string if the character set is not supported or the name is not valid in it.
std::string decode_charset(const std::string &raw, const std::string &charset)
{
    if (charset.empty() || raw.empty())
        return std::string();
    try {
        return boost::locale::conv::to_utf<char>(raw, charset, boost::locale::conv::stop);
    } catch (const std::runtime_error &) { // conversion_error or invalid_charset_error
        return std::string();
    }
}

#ifdef WIN32
// Local code page. With "Beta: Use Unicode UTF-8 for worldwide language support" CP_ACP is UTF-8 itself,
// so the ANSI code page of the system locale is used instead.
UINT legacy_code_page()
{
    UINT cp = ::GetACP();
    if (cp == 65001) {
        wchar_t buf[2] = {0};
        if (::GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTANSICODEPAGE | LOCALE_RETURN_NUMBER, buf, 2)) {
            DWORD def = 0;
            memcpy(&def, buf, sizeof(def));
            if (def >= 1 && def <= 65000 && def != 65001)
                cp = def;
        }
    }
    return cp;
}

std::string decode_code_page(const std::string &raw, UINT cp)
{
    if (cp != 65001 && !raw.empty()) {
        const int size_needed = ::MultiByteToWideChar(cp, 0, raw.data(), int(raw.size()), nullptr, 0);
        if (size_needed > 0) {
            std::wstring wstr_dst(size_needed, 0);
            ::MultiByteToWideChar(cp, 0, raw.data(), int(raw.size()), wstr_dst.data(), size_needed);
            return boost::nowide::narrow(wstr_dst.c_str());
        }
    }
    return Slic3r::decode_path(raw.c_str());
}
#endif

// Decodes an entry name that has neither the UTF-8 flag nor a usable Unicode Path extra field.
// No metadata tells UTF-8 and the local code page apart here, so the bytes decide:
//  - Windows: not UTF-8 -> local code page; with 3 or 4 byte sequences -> UTF-8. The remaining names
//    (ASCII plus 2 byte sequences) read the same as a name made of regular double byte characters,
//    so those win.
//  - macOS / Linux: there is no local code page. Only names that cannot be UTF-8 are decoded, with
//    the character set implied by the UI language.
std::string decode_unflagged(const std::string &raw, const std::string &legacy_charset)
{
#ifdef WIN32
    const UINT cp = legacy_code_page();
    if (is_valid_utf8(raw.data(), raw.size())) {
        if (has_long_utf8_sequence(raw))
            return raw;
        if (cp != 932 && cp != 936 && cp != 949 && cp != 950 && cp != 1361)
            return raw;
        if ((cp == 936 || cp == 950) && !reads_as_double_byte_text(raw))
            return raw;
    }
    return decode_code_page(raw, cp);
#else
    if (!legacy_charset.empty() && !is_valid_utf8(raw.data(), raw.size())) {
        const std::string decoded = decode_charset(raw, legacy_charset);
        if (!decoded.empty())
            return decoded;
    }
    return Slic3r::decode_path(raw.c_str());
#endif
}

std::string decode_zip_unicode_path_extra_field(const std::string& extra, const std::string& path, const std::string& fallback)
{
    size_t offset = 0;
    const mz_uint32 path_crc = mz_crc32(0, reinterpret_cast<const unsigned char*>(path.data()), path.size());

    while (offset + 4 <= extra.size()) {
        const unsigned char* field = reinterpret_cast<const unsigned char*>(extra.data() + offset);
        const std::uint16_t len = field[2] | (static_cast<std::uint16_t>(field[3]) << 8);
        if (offset + 4 + len > extra.size())
            break;

        if (field[0] == 0x75 && field[1] == 0x70 && len >= 5 && field[4] == 0x01) {
            const mz_uint32 stored_crc =
                static_cast<mz_uint32>(field[5]) |
                (static_cast<mz_uint32>(field[6]) << 8) |
                (static_cast<mz_uint32>(field[7]) << 16) |
                (static_cast<mz_uint32>(field[8]) << 24);
            if (stored_crc == path_crc)
                return std::string(extra.data() + offset + 9, extra.data() + offset + 4 + len);
        }

        offset += 4 + len;
    }

    return fallback;
}

bool open_zip(mz_zip_archive *zip, const char *fname, bool isread)
{
    if (!zip) return false;
    const char *mode = isread ? "rb" : "wb";

    FILE *f = nullptr;
#if defined(_MSC_VER) || defined(__MINGW64__)
    f = boost::nowide::fopen(fname, mode);
#elif defined(__GNUC__) && defined(_LARGEFILE64_SOURCE)
    f = fopen64(fname, mode);
#else
    f = fopen(fname, mode);
#endif

    if (!f) {
        zip->m_last_error = MZ_ZIP_FILE_OPEN_FAILED;
        return false;
    }

    bool res = false;
    if (isread)
    {
        res = mz_zip_reader_init_cfile(zip, f, 0, 0);
        if (!res)
            // if we get here it means we tried to open a non-zip file
            // we need to close the file here because the call to mz_zip_get_cfile() made into close_zip() returns a null pointer
            // see: https://github.com/prusa3d/PrusaSlicer/issues/3536
            fclose(f);
    }
    else
        res = mz_zip_writer_init_cfile(zip, f, 0);

    return res;
}

bool close_zip(mz_zip_archive *zip, bool isread)
{
    bool ret = false;
    if (zip) {
        FILE *f = mz_zip_get_cfile(zip);
        ret     = bool(isread ? mz_zip_reader_end(zip)
                          : mz_zip_writer_end(zip));
        if (f) fclose(f);
    }
    return ret;
}
}

bool open_zip_reader(mz_zip_archive *zip, const std::string &fname)
{
    return open_zip(zip, fname.c_str(), true);
}

bool open_zip_writer(mz_zip_archive *zip, const std::string &fname)
{
    return open_zip(zip, fname.c_str(), false);
}

bool close_zip_reader(mz_zip_archive *zip) { return close_zip(zip, true); }
bool close_zip_writer(mz_zip_archive *zip) { return close_zip(zip, false); }

// Character set of legacy (not UTF-8) entry names for systems without a local code page, chosen by
// the UI language ("zh_CN", "zh_TW", "ja_JP", "ko_KR", ...). Empty means: do not guess.
std::string legacy_charset_for_language(const std::string &language_code)
{
    const std::string lang = boost::algorithm::to_lower_copy(language_code);
    if (boost::algorithm::starts_with(lang, "zh")) {
        const bool traditional = lang.find("tw") != std::string::npos || lang.find("hk") != std::string::npos ||
                                 lang.find("hant") != std::string::npos;
        return traditional ? "Big5" : "GBK";
    }
    if (boost::algorithm::starts_with(lang, "ja")) return "SJIS";
    if (boost::algorithm::starts_with(lang, "ko")) return "EUC-KR";
    return std::string();
}

// Decodes the name of a zip entry into UTF-8:
//  1. UTF-8 flag (bit 11) and valid UTF-8            -> bytes as they are
//  2. Unicode Path extra field (0x7075), CRC32 verified
//  3. made on Unix / macOS and valid UTF-8           -> bytes as they are
//  4. otherwise                                      -> decode_unflagged
// The result is always valid UTF-8: boost::filesystem::path throws on anything else and macOS cannot
// create such file names.
std::string decode_archive_entry_path(mz_zip_archive *zip, const mz_zip_archive_file_stat &stat, const std::string &legacy_charset)
{
    if (stat.m_is_utf8 && is_valid_utf8(stat.m_filename, std::strlen(stat.m_filename)))
        return stat.m_filename;

    std::string extra(1024, 0);
    const size_t extra_size = mz_zip_reader_get_extra(zip, stat.m_file_index, extra.data(), (mz_uint) extra.size());

    // Tools on Unix / macOS traditionally store UTF-8 names without setting the flag.
    const bool utf8_without_flag = is_unix_like_host(stat) && is_valid_utf8(stat.m_filename, std::strlen(stat.m_filename));
    const std::string name       = decode_zip_unicode_path_extra_field(
        extra.substr(0, extra_size > 0 ? extra_size - 1 : 0), stat.m_filename,
        utf8_without_flag ? std::string(stat.m_filename) : decode_unflagged(stat.m_filename, legacy_charset));

    return is_valid_utf8(name.data(), name.size()) ? name : boost::nowide::narrow(boost::nowide::widen(name));
}

MZ_Archive::MZ_Archive()
{
    mz_zip_zero_struct(&arch);
}

std::string MZ_Archive::get_errorstr(mz_zip_error mz_err)
{
    switch (mz_err)
    {
    case MZ_ZIP_NO_ERROR:
        return "no error";
    case MZ_ZIP_UNDEFINED_ERROR:
        return L("undefined error");
    case MZ_ZIP_TOO_MANY_FILES:
        return L("too many files");
    case MZ_ZIP_FILE_TOO_LARGE:
        return L("file too large");
    case MZ_ZIP_UNSUPPORTED_METHOD:
        return L("unsupported method");
    case MZ_ZIP_UNSUPPORTED_ENCRYPTION:
        return L("unsupported encryption");
    case MZ_ZIP_UNSUPPORTED_FEATURE:
        return L("unsupported feature");
    case MZ_ZIP_FAILED_FINDING_CENTRAL_DIR:
        return L("failed finding central directory");
    case MZ_ZIP_NOT_AN_ARCHIVE:
        return L("not a ZIP archive");
    case MZ_ZIP_INVALID_HEADER_OR_CORRUPTED:
        return L("invalid header or corrupted");
    case MZ_ZIP_UNSUPPORTED_MULTIDISK:
        return L("unsupported multidisk");
    case MZ_ZIP_DECOMPRESSION_FAILED:
        return L("decompression failed");
    case MZ_ZIP_COMPRESSION_FAILED:
        return L("compression failed");
    case MZ_ZIP_UNEXPECTED_DECOMPRESSED_SIZE:
        return L("unexpected decompressed size");
    case MZ_ZIP_CRC_CHECK_FAILED:
        return L("CRC check failed");
    case MZ_ZIP_UNSUPPORTED_CDIR_SIZE:
        return L("unsupported central directory size");
    case MZ_ZIP_ALLOC_FAILED:
        return L("allocation failed");
    case MZ_ZIP_FILE_OPEN_FAILED:
        return L("file open failed");
    case MZ_ZIP_FILE_CREATE_FAILED:
        return L("file create failed");
    case MZ_ZIP_FILE_WRITE_FAILED:
        return L("file write failed");
    case MZ_ZIP_FILE_READ_FAILED:
        return L("file read failed");
    case MZ_ZIP_FILE_CLOSE_FAILED:
        return L("file close failed");
    case MZ_ZIP_FILE_SEEK_FAILED:
        return L("file seek failed");
    case MZ_ZIP_FILE_STAT_FAILED:
        return L("file stat failed");
    case MZ_ZIP_INVALID_PARAMETER:
        return L("invalid parameter");
    case MZ_ZIP_INVALID_FILENAME:
        return L("invalid filename");
    case MZ_ZIP_BUF_TOO_SMALL:
        return L("buffer too small");
    case MZ_ZIP_INTERNAL_ERROR:
        return L("internal error");
    case MZ_ZIP_FILE_NOT_FOUND:
        return L("file not found");
    case MZ_ZIP_ARCHIVE_TOO_LARGE:
        return L("archive too large");
    case MZ_ZIP_VALIDATION_FAILED:
        return L("validation failed");
    case MZ_ZIP_WRITE_CALLBACK_FAILED:
        return L("write callback failed");
    default:
        break;
    }

    return "unknown error";
}

} // namespace Slic3r
