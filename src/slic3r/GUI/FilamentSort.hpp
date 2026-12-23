#pragma once

#include <cstddef>
#include <filesystem>
#include <iosfwd>
#include <string>
#include <utility>
#include <vector>

#include <wx/string.h>

namespace Slic3r
{
namespace GUI
{

/** @brief Holds the values a row is ordered by, fixed once the row has been built. */
struct FilamentSortItem
{
    wxString    display_name;
    std::string vendor;
    std::string filament_product;
    size_t      original_index{0};
};

/** @brief Stores the optional vendor-specific filament order. */
class FilamentOrder
{
public:
    FilamentOrder() = default;

    /** @brief Parses a filament-order configuration stream and returns an empty order on invalid input. */
    static FilamentOrder from_stream(std::istream &stream);

    /** @brief Reads a configuration file and returns an empty order when it cannot be used; @p error
     *         receives a reason fragment, which the caller logs together with the component name. */
    static FilamentOrder from_file(const std::filesystem::path &path, std::string *error = nullptr);

    /** @brief Returns the configured rank or the maximum value when no rank exists. */
    size_t rank(const std::string &vendor, const std::string &filament_product) const;

    /** @brief Reports whether the configuration contains at least one valid vendor order. */
    bool empty() const;

private:
    using Order  = std::vector<std::string>;
    using Orders = std::vector<std::pair<std::string, Order>>;

    explicit FilamentOrder(Orders orders);

    Orders m_orders;
};

/** @brief Defines an overridable ordering for filament rows. */
class FilamentSorter
{
public:
    FilamentSorter() = default;
    virtual ~FilamentSorter() = default;

    FilamentSorter(const FilamentSorter &)            = delete;
    FilamentSorter &operator=(const FilamentSorter &) = delete;
    FilamentSorter(FilamentSorter &&)                 = delete;
    FilamentSorter &operator=(FilamentSorter &&)      = delete;

    /** @brief Returns whether @p left precedes @p right. */
    virtual bool less(const FilamentSortItem &left, const FilamentSortItem &right) const;

protected:
    /** @brief Applies the default display-name ordering. */
    bool less_by_name(const FilamentSortItem &left, const FilamentSortItem &right) const;
};

/** @brief Defines an overridable ordering for filament vendors. */
class FilamentVendorSorter
{
public:
    FilamentVendorSorter() = default;
    virtual ~FilamentVendorSorter() = default;

    FilamentVendorSorter(const FilamentVendorSorter &)            = delete;
    FilamentVendorSorter &operator=(const FilamentVendorSorter &) = delete;
    FilamentVendorSorter(FilamentVendorSorter &&)                 = delete;
    FilamentVendorSorter &operator=(FilamentVendorSorter &&)      = delete;

    /** @brief Returns whether vendor @p left precedes vendor @p right. */
    virtual bool less(const std::string &left, const std::string &right) const;
};

/** @brief Prioritizes Snapmaker and Generic vendors before lexical vendor order. */
class SystemFilamentVendorSorter final : public FilamentVendorSorter
{
public:
    bool less(const std::string &left, const std::string &right) const override;
};

/** @brief Applies the configured Snapmaker order before the default name ordering. */
class SystemFilamentSorter final : public FilamentSorter
{
public:
    /** @brief Creates a sorter using the supplied immutable filament order. */
    explicit SystemFilamentSorter(FilamentOrder filament_order);

    bool less(const FilamentSortItem &left, const FilamentSortItem &right) const override;

private:
    FilamentOrder m_filament_order;
};

/** @brief Reports whether a vendor is Snapmaker, ignoring case. */
bool is_snapmaker_vendor(const std::string &vendor);

/** @brief Normalizes the known system vendor names to their canonical spelling. */
std::string canonical_vendor(const std::string &vendor);

/**
 * @brief How user filament presets are grouped in the filament popup.
 *
 * The values are the ones upstream OrcaSlicer stores in the "group_filament_presets" app-config key.
 */
enum class UserFilamentGrouping {
    All      = 0, ///< One "Custom" submenu holds every user preset.
    None     = 1, ///< User presets are listed at the top level, without a submenu.
    ByType   = 2, ///< One submenu per resolved filament_type.
    ByVendor = 3, ///< One submenu per resolved filament_vendor.
};

/** @brief Parses the "group_filament_presets" app-config value; an empty or unknown value yields All. */
UserFilamentGrouping user_filament_grouping_from_config(const std::string &value);

/**
 * @brief Returns the submenu key of a user preset under @p grouping.
 *
 * The key is empty for All and None, and for a preset whose vendor or type is missing; the caller
 * labels an empty key under ByType/ByVendor as "Unspecified". A vendor is trimmed and normalised with
 * canonical_vendor(), and the "(Undefined)" placeholder counts as missing.
 */
std::string user_filament_group_key(UserFilamentGrouping grouping, const std::string &vendor, const std::string &type);

/** @brief Orders user submenu keys case-insensitively, with the empty (Unspecified) key last. */
bool user_filament_group_less(const std::string &left, const std::string &right);

/** @brief Returns the product name a configured order matches: the preset name without vendor prefix or printer suffix. */
std::string filament_product_key(const std::string &preset_name, const std::string &vendor);

/** @brief Reads the deployed user copy of the allow-list when it exists, otherwise the shipped resource copy. */
std::filesystem::path choose_allow_list_copy(const std::filesystem::path &user_copy,
                                             const std::filesystem::path &shipped_copy,
                                             bool user_copy_exists);

} // namespace GUI
} // namespace Slic3r
