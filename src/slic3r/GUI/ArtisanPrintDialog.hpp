#ifndef slic3r_ArtisanPrintDialog_hpp_
#define slic3r_ArtisanPrintDialog_hpp_

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include <wx/bitmap.h>
#include <wx/dialog.h>
#include <wx/timer.h>

#include "GUI_Utils.hpp"
#include "slic3r/Utils/ArtisanPrintProtocol.hpp"

class wxGauge;
class wxStaticBitmap;
class wxStaticText;
class wxPanel;
class wxBoxSizer;

namespace Slic3r {
class PartPlate;
namespace GUI {

class Plater;
class ArtisanCard;
class ArtisanFlatButton;
class ArtisanPill;
class ArtisanSelectField;
class ArtisanSwitch;
class ArtisanSwatch;
class ArtisanIcon;
class ArtisanPlateNav;

// Native wxWidgets replacement for the U1 WebPreprintDialog on Artisan RELOADED.
// It owns only the send workflow: device discovery/key, plate/material matching,
// swap (applied at send time), leveling, upload/send progress.
class ArtisanPrintDialog : public DPIDialog
{
public:
    ArtisanPrintDialog(Plater *plater, int plate_idx, bool all_plates);
    ~ArtisanPrintDialog() override;

protected:
    void on_dpi_changed(const wxRect &suggested_rect) override;

private:
    struct PlateView
    {
        int                      index { 0 };
        wxString                 name;
        bool                     sliced { false };
        double                   seconds { 0.0 };
        double                   grams { 0.0 };
        std::vector<Artisan::FilamentUse> filaments;
        std::vector<float>       diameters;
        wxBitmap                 thumb;
    };

    void build_ui();
    void load_devices();
    void save_devices();
    void run_discovery();
    void select_device(int index);
    void probe_current(bool quiet = false);
    void refresh_status();
    void load_plates();
    void update_plate_info();
    void update_ui();
    void on_device_changed(wxCommandEvent &e);
    void on_refresh(wxCommandEvent &e);
    void on_add_device(wxCommandEvent &e);
    void on_plate_changed(wxCommandEvent &e);
    void on_swap(wxCommandEvent &e);
    void on_leveling(wxCommandEvent &e);
    void on_export(wxCommandEvent &e);
    void on_upload(wxCommandEvent &e);
    void on_send(wxCommandEvent &e);
    void on_cancel_upload(wxCommandEvent &e);
    void on_timer(wxTimerEvent &e);
    void on_post_timer(wxTimerEvent &e);
    void start_post_close(bool navigate, const wxString &message);
    void on_close(wxCloseEvent &e);

    bool export_3mf_to(const std::string &path, bool for_send, bool &cancelled);
    void start_transfer(bool upload_only);
    void set_transfer_state(bool sending, const wxString &status, int percent);
    void show_error(const Artisan::HttpError &err, const wxString &phase);
    wxString error_text(const Artisan::HttpError &err) const;
    wxString current_plate_name() const;
    wxString build_upload_name(bool all) const;
    int      selected_plate_1based() const;
    int      selected_export_index(bool all) const;
    bool     material_hard_blocked() const;

    Plater *m_plater { nullptr };
    bool    m_all_plates { false };
    int     m_initial_plate { 1 };

    std::vector<Artisan::Device> m_devices;
    int                          m_device_idx { -1 };
    Artisan::Device              m_device;
    Artisan::Info                m_info;
    Artisan::Status              m_status;
    bool                         m_key_ok { false };
    bool                         m_online { false };
    bool                         m_probing { false };
    bool                         m_status_busy { false };
    bool                         m_map_supported { false };
    int                          m_map_type { 0 };
    bool                         m_swap_desired { false };

    std::vector<PlateView> m_plates;
    int                    m_plate_view_idx { -1 };

    ArtisanSelectField *m_device_choice { nullptr };
    ArtisanFlatButton  *m_refresh_btn { nullptr };
    ArtisanFlatButton  *m_add_btn { nullptr };
    ArtisanPill        *m_device_state { nullptr };
    wxStaticText   *m_device_meta { nullptr };
    wxStaticBitmap *m_thumb { nullptr };
    wxStaticText   *m_plate_name { nullptr };
    ArtisanPill        *m_plate_tag { nullptr };
    wxStaticText       *m_plate_time { nullptr };
    wxStaticText       *m_plate_weight { nullptr };
    ArtisanIcon        *m_plate_time_icon { nullptr };
    ArtisanIcon        *m_plate_weight_icon { nullptr };
    ArtisanIcon        *m_busy_icon { nullptr };
    ArtisanIcon        *m_req_icon[2] { nullptr, nullptr };
    ArtisanPlateNav    *m_plate_nav_ctrl { nullptr };
    ArtisanSelectField *m_plate_choice { nullptr };
    wxPanel            *m_all_list_panel { nullptr };
    wxBoxSizer         *m_all_list_sizer { nullptr };
    std::vector<ArtisanCard *> m_all_plate_cards;
    ArtisanPill        *m_start_plate_pill { nullptr };
    wxStaticText       *m_material_title { nullptr };
    wxStaticText       *m_all_count { nullptr };
    ArtisanCard        *m_nozzle_card[2] { nullptr, nullptr };
    ArtisanSwatch  *m_swatch[2] { nullptr, nullptr };
    wxStaticText   *m_slot_title[2] { nullptr, nullptr };
    wxStaticText   *m_slot_type[2] { nullptr, nullptr };
    wxStaticText   *m_slot_present[2] { nullptr, nullptr };
    wxStaticText   *m_slot_need[2] { nullptr, nullptr };
    ArtisanPill        *m_slot_match[2] { nullptr, nullptr };
    ArtisanFlatButton  *m_swap_btn { nullptr };
    wxStaticText       *m_swap_state { nullptr };
    ArtisanCard        *m_level_card { nullptr };
    ArtisanSwitch      *m_leveling_chk { nullptr };
    wxStaticText       *m_busy_note { nullptr };
    wxStaticText       *m_footer_note { nullptr };
    ArtisanFlatButton  *m_export_btn { nullptr };
    ArtisanFlatButton  *m_upload_btn { nullptr };
    ArtisanFlatButton  *m_send_btn { nullptr };
    ArtisanFlatButton  *m_cancel_btn { nullptr };
    wxStaticText   *m_status_text { nullptr };
    wxGauge        *m_gauge { nullptr };

    wxTimer        *m_timer { nullptr };
    wxTimer        *m_post_timer { nullptr };
    int             m_post_remaining { 0 };
    bool            m_post_navigate { false };
    bool            m_post_closing { false };
    wxString        m_post_message;
    std::shared_ptr<std::atomic_bool> m_cancel_flag;
    bool             m_transferring { false };
    bool             m_closing { false };

};

} // namespace GUI
} // namespace Slic3r

#endif // slic3r_ArtisanPrintDialog_hpp_
