#ifndef slic3r_PresetComboBoxes_hpp_
#define slic3r_PresetComboBoxes_hpp_

//#include <wx/bmpcbox.h>
#include <cstddef>
#include "libslic3r/Config.hpp"
#include <functional>
#include <string>
#include <wx/colour.h>
#include <vector>
#include "libslic3r/PrintConfig.hpp"
#include <map>
#include <utility>
#include <wx/event.h>
#include <wx/colourdata.h>
#include <wx/gdicmn.h>
#include <wx/clrpicker.h>

#include "libslic3r/FilamentColorLibrary.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/NozzleFilamentPresets.hpp"
#include "wxExtensions.hpp"
#include "BitmapComboBox.hpp"
#include "Widgets/ComboBox.hpp"
#include "GUI_Utils.hpp"
#include "EncodedFilament.hpp"

class wxString;
class wxTextCtrl;
class wxStaticText;
class ScalableButton;
class wxBoxSizer;
class wxComboBox;
class wxStaticBitmap;

namespace Slic3r {

namespace GUI {

class BitmapCache;

// A selector's row as a pick of a preset by name sees it.
struct PresetRow
{
    std::string stored;         // the preset name the row stores; empty for a row that stores none, as an AMS filament's
    std::string label;          // what the row shows
    bool        marker = false; // a group header or another row that is not a preset
};
// The index of the row a pick of preset `name` selects: the row that stores `name`, else the first
// that stores no name and is labelled `name`; never a marker. -1 when there is none.
int row_for_preset(const std::vector<PresetRow>& rows, const std::string& name);

// ---------------------------------
// ***  PresetComboBox  ***
// ---------------------------------

// BitmapComboBox used to presets list on Sidebar and Tabs
class PresetComboBox : public ::ComboBox // BBS
{
    bool m_show_all { false };
public:
    PresetComboBox(wxWindow* parent, Preset::Type preset_type, const wxSize& size = wxDefaultSize, PresetBundle* preset_bundle = nullptr);
    ~PresetComboBox();

	enum LabelItemType : std::size_t {
		LABEL_ITEM_PHYSICAL_PRINTER = 0xffffff01,
        LABEL_ITEM_PRINTER_MODELS,
		LABEL_ITEM_DISABLED,
		LABEL_ITEM_MARKER,
		LABEL_ITEM_PHYSICAL_PRINTERS,
		LABEL_ITEM_WIZARD_PRINTERS,
        LABEL_ITEM_WIZARD_FILAMENTS,
        LABEL_ITEM_WIZARD_MATERIALS,
        LABEL_ITEM_WIZARD_ADD_PRINTERS,

        LABEL_ITEM_MAX,
	};

    enum FilamentAMSType :unsigned int {
        ORIGINAL ,
        FROM_AMS,
    };

    void set_label_marker(int item, LabelItemType label_item_type = LABEL_ITEM_MARKER);
    bool set_printer_technology(PrinterTechnology pt);

    // True for a row that is a group header, a marker or disabled: not a selectable preset.
    bool is_marker_item(int item);
    // Snapmaker Orca: an AMS or Machine Filament row of the current list.
    bool is_tray_item(int item);
    // How a caller-supplied preset name resolved against this combo's items.
    struct NameMatch
    {
        int         item      = -1;    // first matching item, or -1
        bool        ambiguous = false; // two distinct items carry this name
        std::string internal_name;     // internal preset name of the match (empty when none)
    };
    // Resolves `requested` by the name each item shows: its display label, or its stored item alias
    // (the internal preset name, or the printer model for a system printer preset). Names are
    // compared with the modified-dirty suffix removed, i.e. exactly what the dropdown shows, so this
    // respects the combo's real selectable model (visibility, show-incompatible state, and for a
    // filament slot combo that slot's compatibility). A name two distinct items carry is reported
    // ambiguous instead of being resolved by position. Used by scripts and automation.
    NameMatch find_by_name(const std::string& requested);
    // The item a pick of `preset_name` selects (row_for_preset()), or -1. `preset_name` is a name as
    // find_by_name() resolves one (internal_name): a preset's name, or the label of a row that stores
    // none.
    int item_for_preset(const std::string& preset_name);

    void set_selection_changed_function(std::function<void(int)> sel_changed) { on_selection_changed = sel_changed; }

    bool is_selected_physical_printer();

    bool is_selected_printer_model();

    // Return true, if physical printer was selected
    // and next internal selection was accomplished
    bool selection_is_changed_according_to_physical_printers();

    void update(std::string select_preset);
    // select preset which is selected in PreseBundle
    void update_from_bundle();

    // BBS: printer
    void add_connected_printers(std::string selected, bool alias_name = false);
    int  selected_connected_printer() const;

    // BBS: ams
    bool add_ams_filaments(std::string selected, bool alias_name = false);
    int  selected_ams_filament() const;

    void set_filament_idx(const int extr_idx) { m_filament_idx = extr_idx; }
    int  get_filament_idx() const { return m_filament_idx; }

    std::string get_selected_dev_id() const { return m_selected_dev_id; }
    void clear_selected_dev_id() { m_selected_dev_id.clear(); }

    // BBS
    wxString get_tooltip(const Preset& preset);

    wxString get_preset_item_name(unsigned int index);

    static wxColor different_color(wxColor const & color);

    virtual wxString get_preset_name(const Preset& preset);
    Preset::Type     get_type() { return m_type; }
    void             show_all(bool show_all);
    virtual void update();
    virtual void msw_rescale();
    virtual void sys_color_changed();
    virtual void OnSelect(wxCommandEvent& evt);

protected:
    typedef std::size_t Marker;
    std::function<void(int)>    on_selection_changed { nullptr };

    Preset::Type        m_type;
    std::string         m_main_bitmap_name;

    PresetBundle*       m_preset_bundle {nullptr};
    PresetCollection*   m_collection {nullptr};

    // Caching bitmaps for the all bitmaps, used in preset comboboxes
    static BitmapCache& bitmap_cache();

    // Indicator, that the preset is compatible with the selected printer.
    ScalableBitmap      m_bitmapCompatible;
    // Indicator, that the preset is NOT compatible with the selected printer.
    ScalableBitmap      m_bitmapIncompatible;

    int m_last_selected;
    int m_em_unit;
    // Snapmaker: swallow mouse-wheel events while the drop-down is closed so scrolling the
    // sidebar cannot silently switch the selected preset.
    bool m_suppress_change { true };

    // BBS: ams
    int  m_filament_idx       = -1;
    int m_first_ams_filament = 0;
    int m_last_ams_filament = 0;

    // Snapmaker Orca: filament presets follow the nozzle size of their tool head (NozzleFilamentPresets.hpp).
    // True, with `state` filled, when this combo is a slot under that rule; else Preset::is_compatible applies.
    bool filament_slot_state(NozzleFilament::State &state) const;
    // The version of the machine-reported filament `filament_name` for the nozzle size of the slot's
    // tool head; `mainline_match` (may be nullptr) when that is the printer preset's size or no such version exists.
    const Preset* machine_filament_for_slot(const NozzleFilament::State &state, const std::string &filament_name, const Preset *mainline_match) const;
    // Size marker ("0.2 mm") for a preset pinned to a nozzle size other than the slot's tool head or
    // the printer preset, else empty. Display only, put before the label (size_marked_label) so a
    // narrow combo cuts the name; the item alias keeps the preset name.
    wxString nozzle_size_marker(const NozzleFilament::State &state, const Preset &preset) const;
    // "0.2" for 0.2, "0.25" for 0.25: the number of a nozzle size as the markers spell it.
    static std::string nozzle_size_text(double size);

    // parameters for an icon's drawing
    int icon_height;
    int norm_icon_width;
    int thin_icon_width;
    int wide_icon_width;
    int space_icon_width;
    int thin_space_icon_width;
    int wide_space_icon_width;

    // BBS: printer
    int m_first_printer_idx = 0;
    int m_last_printer_idx  = 0;

    std::string              m_selected_dev_id;

    PrinterTechnology printer_technology {ptAny};

    void invalidate_selection();
    void validate_selection(bool predicate = false);
    void update_selection();

    // BBS: ams
    int  update_ams_color();

#ifdef __linux__
    static const char* separator_head() { return "-- "; }
    static const char* separator_tail() { return " --"; }
#else // __linux__
    static const char* separator_head() { return "--"; }
    static const char* separator_tail() { return " --"; }
#endif // __linux__
    static wxString    separator(const std::string& label);

    wxBitmap* get_bmp(  std::string bitmap_key, bool wide_icons, const std::string& main_icon_name,
                        bool is_compatible = true, bool is_system = false, bool is_single_bar = false,
                        const std::string& filament_rgb = "", const std::string& extruder_rgb = "", const std::string& material_rgb = "");

    wxBitmap* get_bmp(  std::string bitmap_key, const std::string& main_icon_name, const std::string& next_icon_name,
                        bool is_enabled = true, bool is_compatible = true, bool is_system = false);

    wxBitmap *get_bmp(Preset const &preset);

private:
    void fill_width_height();
};


// ---------------------------------
// ***  PlaterPresetComboBox  ***
// ---------------------------------

class PlaterPresetComboBox : public PresetComboBox
{
public:
    PlaterPresetComboBox(wxWindow *parent, Preset::Type preset_type);
    ~PlaterPresetComboBox();

    ScalableButton* edit_btn { nullptr };

    // BBS
    wxButton* clr_picker { nullptr };
    wxColourData m_clrData;

    wxColor get_color() { return m_color; }

    // Opens this slot's preset in its tab; `show_tab` false only loads it, without showing the tab.
    bool switch_to_tab(bool show_tab = true);
    void ChangeExtruderColor();
    void show_add_menu();
    void show_edit_menu();

    wxString get_preset_name(const Preset& preset) override;
    void update() override;
    void msw_rescale() override;
    void OnSelect(wxCommandEvent& evt) override;
    // The selector's own part of a pick of `item`, which OnSelect() runs before the plater's: the item
    // becomes the last selection and, for a filament, the slot's colour follows the preset.
    void item_picked(int item);
    void update_badge_according_flag();
    void set_sync_badge(bool show);

    EncodedFilamentColor get_cur_color_info();
    void show_default_color_picker();
    void sync_colour_config(const std::vector<std::string> &clrs, bool is_gradient);
    void sys_color_changed() override;

    // 设置按钮显示状态（用于打印机类型的combobox）
    void set_show_connection_button(bool show);
    void set_show_machine_connecting_button(bool show);
    void set_show_edit_button(bool show);
    
    bool get_show_connection_button() const { return m_show_connection_button; }
    bool get_show_machine_connecting_button() const { return m_show_machine_connecting_button; }
    bool get_show_edit_button() const { return m_show_edit_button; }
    
    // 绑定按钮点击事件
    void bind_connection_button_handler(std::function<void()> handler);
    void bind_machine_connecting_button_handler(std::function<void()> handler);
    void bind_edit_button_handler(std::function<void()> handler);
    
    // 设置按钮tooltip
    void set_connection_tooltip(const wxString& tooltip);
    void set_machine_connecting_tooltip(const wxString& tooltip);

protected:
    void paintEvent(wxPaintEvent& evt);
    void render(wxDC& dc);
    void onMouseLeftDown(wxMouseEvent& evt);
    void onMouseLeftUp(wxMouseEvent& evt);
    void onMouseEnter(wxMouseEvent& evt);
    void onMouseLeave(wxMouseEvent& evt);
    void onMouseMove(wxMouseEvent& evt);

private:
    // BBS
    wxColor m_color;
    bool    m_sync_badge{false};
    
    // 按钮显示标志（仅用于打印机类型）
    bool m_show_connection_button { false };
    bool m_show_machine_connecting_button { false };
    bool m_show_edit_button { false };
    
    // 按钮图标
    ScalableBitmap m_connection_icon;
    ScalableBitmap m_machine_connecting_icon;
    ScalableBitmap m_edit_icon;
    
    // 鼠标悬停状态
    enum class HoverState {
        NONE,
        CONNECTION_BTN,
        MACHINE_CONNECTING_BTN,
        EDIT_BTN,
        DROPDOWN
    };
    HoverState m_hover_state { HoverState::NONE };
    
    // 事件处理函数
    std::function<void()> m_connection_btn_handler;
    std::function<void()> m_machine_connecting_btn_handler;
    std::function<void()> m_edit_btn_handler;
    
    // Tooltip相关
    wxString m_connection_tooltip;
    wxString m_machine_connecting_tooltip;
    
    // 计算各个区域的矩形
    wxRect get_connection_btn_rect() const;
    wxRect get_machine_connecting_btn_rect() const;
    wxRect get_edit_btn_rect() const;
    wxRect get_dropdown_rect() const;

    void SelectLegacyFilamentColor();
    void ApplyFilamentColor(const FilamentColor& colorData);
    std::string CurrentFilamentPresetName() const;
    std::string CurrentFilamentId() const;
};


// ---------------------------------
// ***  TabPresetComboBox  ***
// ---------------------------------

class TabPresetComboBox : public PresetComboBox
{
    bool show_incompatible {false};
    bool m_enable_all {false};

public:
    TabPresetComboBox(wxWindow *parent, Preset::Type preset_type);
    ~TabPresetComboBox() {}
    void set_show_incompatible_presets(bool show_incompatible_presets) {
        show_incompatible = show_incompatible_presets;
    }

    wxString get_preset_name(const Preset& preset) override;
    void update() override;
    void update_dirty();
    void msw_rescale() override;
    void OnSelect(wxCommandEvent& evt) override;

    void set_enable_all(bool enable=true) { m_enable_all = enable; }

    PresetCollection*   presets()   const { return m_collection; }
    Preset::Type        type()      const { return m_type; }
};

// ---------------------------------
// ***  CalibrateFilamentComboBox  ***
// ---------------------------------

class CalibrateFilamentComboBox : public PlaterPresetComboBox
{
public:
    CalibrateFilamentComboBox(wxWindow *parent);
    ~CalibrateFilamentComboBox();

    void load_tray(DynamicPrintConfig & config);

    void update() override;
    void msw_rescale() override;
    void OnSelect(wxCommandEvent &evt) override;
    const Preset* get_selected_preset() { return m_selected_preset; }
    std::string get_tray_name() { return m_tray_name; }
    std::string get_tag_uid() { return m_tag_uid; }
    bool is_tray_exist() { return m_filament_exist; }
    bool is_compatible_with_printer() { return m_is_compatible; }

private:
    std::string m_tray_name;
    std::string m_filament_id;
    std::string m_tag_uid;
    std::string m_filament_type;
    std::string m_filament_color;
    bool m_filament_exist{false};
    bool m_is_compatible{true};
    const Preset* m_selected_preset = nullptr;
    std::map<wxString, std::pair<std::string, wxBitmap*>> m_nonsys_presets;
    std::map<wxString, std::pair<std::string, wxBitmap*>> m_system_presets;
};

} // namespace GUI
} // namespace Slic3r

#endif
