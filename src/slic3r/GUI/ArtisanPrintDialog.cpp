#include "ArtisanPrintDialog.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>

#include <wx/app.h>
#include <wx/button.h>
#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/dcclient.h>
#include <wx/graphics.h>
#include <wx/menu.h>
#include <wx/popupwin.h>
#include <wx/region.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/datetime.h>
#include <wx/filedlg.h>
#include <wx/gauge.h>
#include <wx/image.h>
#include <wx/listbox.h>
#include <wx/panel.h>
#include <wx/sizer.h>
#include <wx/statbmp.h>
#include <wx/statbox.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/textdlg.h>
#include <wx/utils.h>
#include <wx/weakref.h>

#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "slic3r/GUI/PartPlate.hpp"
#include "slic3r/Utils/ArtisanPrintClient.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/GCode/ThumbnailData.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"

namespace Slic3r {
namespace GUI {

using Artisan::PrintClient;

// ---- small owner-drawn controls: native macOS buttons/choice/checkbox cannot
// express the warm wireframe's rounded surfaces and borders. ----
class ArtisanIcon : public wxControl
{
public:
    enum class Type { Clock, File, Thermometer, Warning, Check, Swap, Close };

    ArtisanIcon(wxWindow *parent, Type type, const wxColour &color, int size = 16)
        : wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_type(type), m_color(color), m_size(size)
    {
        SetBackgroundColour(parent->GetBackgroundColour());
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(FromDIP(wxSize(size, size)));
        Bind(wxEVT_PAINT, &ArtisanIcon::on_paint, this);
    }
    void set_color(const wxColour &color) { m_color = color; Refresh(); }
    void set_type(Type type) { m_type = type; Refresh(); }

protected:
    wxSize DoGetBestSize() const override { return GetMinSize(); }

private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : wxColour(255, 249, 242)));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const double s = m_size;
        const double c = s / 2.0;
        gc->SetPen(wxPen(m_color, 1));
        gc->SetBrush(*wxTRANSPARENT_BRUSH);
        switch (m_type) {
        case Type::Clock:
            gc->DrawEllipse(2, 2, s - 4, s - 4);
            gc->StrokeLine(c, c, c, c - 4);
            gc->StrokeLine(c, c, c + 3, c + 1);
            break;
        case Type::File:
            gc->StrokeLine(3, 2, s - 5, 2);
            gc->StrokeLine(s - 5, 2, s - 2, 5);
            gc->StrokeLine(s - 2, 5, s - 2, s - 2);
            gc->StrokeLine(s - 2, s - 2, 3, s - 2);
            gc->StrokeLine(3, s - 2, 3, 2);
            gc->StrokeLine(s - 5, 2, s - 5, 5);
            gc->StrokeLine(s - 5, 5, s - 2, 5);
            break;
        case Type::Thermometer:
            gc->SetBrush(*wxTRANSPARENT_BRUSH);
            gc->DrawRoundedRectangle(c - 2.5, 1.5, 5, 9, 2.5);
            gc->DrawEllipse(c - 3.5, 9, 7, 7);
            gc->StrokeLine(c - 3, 6, c + 3, 6);
            break;
        case Type::Warning:
            gc->StrokeLine(c, 2, s - 2, s - 2);
            gc->StrokeLine(s - 2, s - 2, 2, s - 2);
            gc->StrokeLine(2, s - 2, c, 2);
            gc->StrokeLine(c, 6, c, s - 6);
            gc->StrokeLine(c, s - 4, c, s - 3);
            break;
        case Type::Check:
            gc->StrokeLine(2, c, c - 2, s - 4);
            gc->StrokeLine(c - 2, s - 4, s - 2, 3);
            break;
        case Type::Swap:
            gc->StrokeLine(2, c - 3, s - 4, c - 3);
            gc->StrokeLine(s - 4, c - 3, s - 7, c - 6);
            gc->StrokeLine(s - 4, c - 3, s - 7, c);
            gc->StrokeLine(s - 2, c + 3, 4, c + 3);
            gc->StrokeLine(4, c + 3, 7, c);
            gc->StrokeLine(4, c + 3, 7, c + 6);
            break;
        case Type::Close:
            gc->StrokeLine(3, 3, s - 3, s - 3);
            gc->StrokeLine(s - 3, 3, 3, s - 3);
            break;
        }
    }

    Type m_type;
    wxColour m_color;
    int m_size;
};

class ArtisanCard : public wxPanel
{
public:
    ArtisanCard(wxWindow *parent, const wxColour &bg, const wxColour &border, int radius, bool dashed = false)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_bg(bg), m_border(border), m_radius(radius), m_dashed(dashed)
    {
        SetBackgroundColour(bg);
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, &ArtisanCard::on_paint, this);
    }

    void set_surface(const wxColour &bg, const wxColour &border)
    {
        m_bg = bg;
        m_border = border;
        SetBackgroundColour(bg);
        for (wxWindow *child : GetChildren()) {
            if (child->GetBackgroundColour() != bg)
                child->SetBackgroundColour(bg);
        }
        Refresh();
    }

    void set_dashed(bool dashed) { m_dashed = dashed; Refresh(); }

private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : m_bg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;
        const wxRect r = GetClientRect();
        gc->SetBrush(wxBrush(m_bg));
        wxPen pen(m_border, 1);
        if (m_dashed)
            pen.SetStyle(wxPENSTYLE_SHORT_DASH);
        gc->SetPen(pen);
        gc->DrawRoundedRectangle(r.x + 0.5, r.y + 0.5, r.width - 1, r.height - 1, m_radius);
    }

    wxColour m_bg;
    wxColour m_border;
    int      m_radius;
    bool     m_dashed;
};

class ArtisanPlateNav : public wxControl
{
public:
    explicit ArtisanPlateNav(wxWindow *parent)
        : wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCursor(wxCursor(wxCURSOR_HAND));
        SetMinSize(FromDIP(wxSize(220, 38)));
        Bind(wxEVT_PAINT, &ArtisanPlateNav::on_paint, this);
        Bind(wxEVT_LEFT_UP, &ArtisanPlateNav::on_click, this);
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent &) { m_hover = true; Refresh(); });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &) { m_hover = false; Refresh(); });
    }

    void set_text(const wxString &text) { m_text = text; Refresh(); }
    void set_can_step(bool prev, bool next) { m_can_prev = prev; m_can_next = next; Refresh(); }
    std::function<void(int)> on_step;

protected:
    wxSize DoGetBestSize() const override { return FromDIP(wxSize(220, 38)); }

private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : wxColour(246, 239, 230)));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc)
            return;
        const wxRect r = GetClientRect();
        gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);
        gc->SetBrush(wxBrush(m_hover ? wxColour(243, 226, 214) : wxColour(255, 249, 242)));
        gc->SetPen(wxPen(wxColour(231, 217, 200), 1));
        gc->DrawRoundedRectangle(r.x + 0.5, r.y + 0.5, r.width - 1, r.height - 1, 16);

        const wxColour arrow = m_hover ? wxColour(90, 42, 18) : wxColour(94, 74, 59);
        gc->SetPen(wxPen(arrow, 1.5));
        if (m_can_prev) {
            gc->StrokeLine(18, r.height / 2.0, 28, r.height / 2.0 - 5);
            gc->StrokeLine(18, r.height / 2.0, 28, r.height / 2.0 + 5);
        }
        if (m_can_next) {
            gc->StrokeLine(r.width - 18, r.height / 2.0, r.width - 28, r.height / 2.0 - 5);
            gc->StrokeLine(r.width - 18, r.height / 2.0, r.width - 28, r.height / 2.0 + 5);
        }

        gc->SetFont(GetFont(), wxColour(94, 74, 59));
        double tw = 0, th = 0;
        gc->GetTextExtent(m_text, &tw, &th);
        gc->DrawText(m_text, (r.width - tw) / 2.0, (r.height - th) / 2.0);
    }

    void on_click(wxMouseEvent &e)
    {
        if (e.GetX() < 42 && m_can_prev && on_step)
            on_step(-1);
        else if (e.GetX() > GetSize().x - 42 && m_can_next && on_step)
            on_step(1);
    }

    wxString m_text;
    bool m_can_prev { true };
    bool m_can_next { true };
    bool m_hover { false };
};

class ArtisanFlatButton : public wxControl
{
public:
    enum class Kind { Solid, Outline, Ghost };

    ArtisanFlatButton(wxWindow *parent, wxWindowID id, const wxString &label, Kind kind,
                      const wxColour &bg, const wxColour &fg, const wxColour &border,
                      int radius = 16, bool bold = true)
        : wxControl(parent, id, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_label(label), m_kind(kind),
          m_bg(bg), m_fg(fg), m_border(border), m_radius(radius)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCursor(wxCursor(wxCURSOR_HAND));
        SetFont(bold ? parent->GetFont().Bold() : parent->GetFont());
        int tw = 0, th = 0;
        GetTextExtent(label, &tw, &th);
        SetMinSize(wxSize(std::max(FromDIP(76), tw + FromDIP(24)), FromDIP(36)));
        Bind(wxEVT_PAINT, &ArtisanFlatButton::on_paint, this);
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent &) { m_hover = true; Refresh(); });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &) { m_hover = false; m_pressed = false; Refresh(); });
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent &) { if (IsEnabled()) { m_pressed = true; CaptureMouse(); Refresh(); } });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent &e) {
            if (m_pressed) {
                m_pressed = false;
                if (HasCapture()) ReleaseMouse();
                Refresh();
                if (GetClientRect().Contains(e.GetPosition())) {
                    wxCommandEvent evt(wxEVT_BUTTON, GetId());
                    evt.SetEventObject(this);
                    GetEventHandler()->ProcessEvent(evt);
                }
            }
        });
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent &) { m_pressed = false; Refresh(); });
    }

    void set_colors(const wxColour &bg, const wxColour &fg, const wxColour &border)
    {
        m_bg = bg; m_fg = fg; m_border = border; Refresh();
    }
    bool Enable(bool enable = true) override
    {
        const bool ok = wxControl::Enable(enable);
        Refresh();
        return ok;
    }
    void set_label_text(const wxString &label) { m_label = label; Refresh(); }
    wxString label_text() const { return m_label; }

protected:
    wxSize DoGetBestSize() const override
    {
        const wxSize min = GetMinSize();
        return (min.x > 0 && min.y > 0) ? min : FromDIP(wxSize(88, 36));
    }

private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : m_bg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const wxRect r = GetClientRect();
        wxColour bg = m_bg;
        wxColour fg = m_fg;
        wxColour border = m_border;
        if (!IsEnabled()) {
            bg = wxColour(0xef, 0xe3, 0xd5);
            fg = wxColour(0x8b, 0x78, 0x68);
            border = wxColour(0xd6, 0xc5, 0xb3);
        } else if (m_pressed) {
            bg = bg.ChangeLightness(m_kind == Kind::Solid ? 88 : 94);
        } else if (m_hover) {
            if (m_kind == Kind::Outline)
                bg = wxColour(243, 226, 214);
            else if (m_kind == Kind::Ghost)
                bg = wxColour(239, 229, 217);
            else
                bg = bg.ChangeLightness(112);
        }
        if (m_kind != Kind::Ghost) {
            gc->SetBrush(wxBrush(bg));
            gc->SetPen(wxPen(border, m_kind == Kind::Outline ? 2 : 1));
            gc->DrawRoundedRectangle(r.x + 1, r.y + 1, r.width - 2, r.height - 2, m_radius);
        }
        gc->SetFont(GetFont(), fg);
        const wxString text = m_label;
        double tw = 0, th = 0;
        gc->GetTextExtent(text, &tw, &th);
        gc->DrawText(text, (r.width - tw) / 2.0, (r.height - th) / 2.0);
    }

    wxString m_label;
    Kind     m_kind;
    wxColour m_bg, m_fg, m_border;
    int      m_radius;
    bool     m_hover { false };
    bool     m_pressed { false };
};

class ArtisanPill : public wxControl
{
public:
    ArtisanPill(wxWindow *parent, const wxString &text, const wxColour &bg, const wxColour &fg)
        : wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_text(text), m_bg(bg), m_fg(fg)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(FromDIP(wxSize(44, 22)));
        Bind(wxEVT_PAINT, &ArtisanPill::on_paint, this);
    }
    void set_text(const wxString &text)
    {
        m_text = text;
        int w = 0, h = 0;
        GetTextExtent(text, &w, &h);
        SetMinSize(wxSize(w + FromDIP(16), FromDIP(22)));
        Refresh();
    }
    void set_colors(const wxColour &bg, const wxColour &fg) { m_bg = bg; m_fg = fg; Refresh(); }
    wxString text() const { return m_text; }
protected:
    wxSize DoGetBestSize() const override
    {
        const wxSize min = GetMinSize();
        return (min.x > 0 && min.y > 0) ? min : FromDIP(wxSize(56, 22));
    }
private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : m_bg));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const wxRect r = GetClientRect();
        gc->SetBrush(wxBrush(m_bg));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle(r.x + 0.5, r.y + 0.5, r.width - 1, r.height - 1, r.height / 2.0);
        gc->SetFont(GetFont(), m_fg);
        double tw = 0, th = 0;
        gc->GetTextExtent(m_text, &tw, &th);
        gc->DrawText(m_text, (r.width - tw) / 2.0, (r.height - th) / 2.0);
    }
    wxString m_text;
    wxColour m_bg, m_fg;
};

class ArtisanSelectPopup : public wxDialog
{
public:
    ArtisanSelectPopup(wxWindow *parent, const std::vector<wxString> &items, int selected, const wxPoint &screen_pos,
                       int width, std::function<void(int)> on_pick)
        : wxDialog(parent, wxID_ANY, wxEmptyString, screen_pos, wxSize(width, 40 * (int)items.size()),
                   wxBORDER_NONE | wxFRAME_NO_TASKBAR | wxWANTS_CHARS)
        , m_on_pick(std::move(on_pick))
    {
        const wxColour surface(255, 249, 242);
        SetBackgroundColour(surface);
        auto *card = new ArtisanCard(this, surface, wxColour(231, 217, 200), 10);
        auto *root = new wxBoxSizer(wxVERTICAL);
        for (int i = 0; i < (int)items.size(); ++i) {
            auto *row = new wxPanel(card);
            row->SetBackgroundColour(i == selected ? wxColour(243, 226, 214) : surface);
            row->SetMinSize(FromDIP(wxSize(width, 40)));
            const wxColour normal = i == selected ? wxColour(243, 226, 214) : surface;
            auto *text = new wxStaticText(row, wxID_ANY, items[i]);
            text->SetForegroundColour(wxColour(43, 29, 20));
            text->SetBackgroundColour(normal);
            auto *rs = new wxBoxSizer(wxHORIZONTAL);
            rs->Add(text, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(14));
            row->SetSizer(rs);
            auto pick = [this, i](wxMouseEvent &) {
                if (m_on_pick)
                    m_on_pick(i);
                Destroy();
            };
            row->Bind(wxEVT_LEFT_UP, pick);
            text->Bind(wxEVT_LEFT_UP, pick);
            row->Bind(wxEVT_ENTER_WINDOW, [row, text](wxMouseEvent &) {
                row->SetBackgroundColour(wxColour(243, 226, 214));
                text->SetBackgroundColour(wxColour(243, 226, 214));
                row->Refresh();
                text->Refresh();
            });
            row->Bind(wxEVT_LEAVE_WINDOW, [row, text, normal](wxMouseEvent &) {
                row->SetBackgroundColour(normal);
                text->SetBackgroundColour(normal);
                row->Refresh();
                text->Refresh();
            });
            root->Add(row, 0, wxEXPAND);
        }
        card->SetSizer(root);
        auto *outer = new wxBoxSizer(wxVERTICAL);
        outer->Add(card, 1, wxEXPAND);
        SetSizer(outer);
        Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent &e) {
            if (e.GetKeyCode() == WXK_ESCAPE)
                Destroy();
            else
                e.Skip();
        });
        Bind(wxEVT_ACTIVATE, [this](wxActivateEvent &e) {
            if (!e.GetActive())
                Destroy();
            e.Skip();
        });
    }

    void show_popup()
    {
        Show();
        Raise();
        SetFocus();
    }

private:
    std::function<void(int)> m_on_pick;
};
class ArtisanSelectField : public wxControl
{
public:
    ArtisanSelectField(wxWindow *parent, bool with_printer)
        : wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_with_printer(with_printer)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCursor(wxCursor(wxCURSOR_HAND));
        SetMinSize(FromDIP(wxSize(480, 38)));
        Bind(wxEVT_PAINT, &ArtisanSelectField::on_paint, this);
        Bind(wxEVT_LEFT_UP, &ArtisanSelectField::on_click, this);
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent &) { m_hover = true; Refresh(); });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &) { m_hover = false; Refresh(); });
    }
    void set_items(const std::vector<wxString> &items)
    {
        m_items = items;
        if (m_selection >= (int)m_items.size())
            m_selection = m_items.empty() ? -1 : (int)m_items.size() - 1;
        Refresh();
    }
    void set_selection(int index) { m_selection = index; Refresh(); }
    int  selection() const { return m_selection; }

protected:
    wxSize DoGetBestSize() const override
    {
        const wxSize min = GetMinSize();
        return (min.x > 0 && min.y > 0) ? min : FromDIP(wxSize(480, 38));
    }

private:
    void on_click(wxMouseEvent &)
    {
        if (m_items.empty() || !IsEnabled())
            return;
        if (m_items.size() == 1) {
            if (m_selection != 0) {
                m_selection = 0;
                Refresh();
                wxCommandEvent evt(wxEVT_CHOICE, GetId());
                evt.SetEventObject(this);
                evt.SetInt(0);
                GetEventHandler()->ProcessEvent(evt);
            }
            return;
        }
        auto *popup = new ArtisanSelectPopup(this, m_items, m_selection,
                                             ClientToScreen(wxPoint(0, GetSize().y + 4)),
                                             std::min(GetSize().x, FromDIP(360)),
                                             [this](int idx) {
                                                 if (idx < 0 || idx >= (int)m_items.size())
                                                     return;
                                                 m_selection = idx;
                                                 Refresh();
                                                 wxCommandEvent evt(wxEVT_CHOICE, GetId());
                                                 evt.SetEventObject(this);
                                                 evt.SetInt(idx);
                                                 GetEventHandler()->ProcessEvent(evt);
                                             });
        popup->show_popup();
    }

    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : wxColour(255, 249, 242)));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const wxRect r = GetClientRect();
        gc->SetBrush(wxBrush(m_hover ? wxColour(243, 226, 214) : wxColour(255, 249, 242)));
        gc->SetPen(wxPen(m_hover ? wxColour(0xa9, 0x54, 0x2a) : wxColour(0xcd, 0xb9, 0xa6), 1));
        gc->DrawRoundedRectangle(r.x + 0.5, r.y + 0.5, r.width - 1, r.height - 1, 16);
        int text_x = r.x + 12;
        if (m_with_printer) {
            gc->SetBrush(wxBrush(wxColour(0x6e, 0x5a, 0x4b)));
            gc->SetPen(*wxTRANSPARENT_PEN);
            gc->DrawRoundedRectangle(text_x, r.y + 13, 15, 10, 2);
            gc->DrawRectangle(text_x + 2, r.y + 10, 11, 3);
            gc->SetBrush(wxBrush(wxColour(255, 249, 242)));
            gc->DrawRectangle(text_x + 3, r.y + 21, 9, 5);
            text_x += 24;
        }
        const wxString text = (m_selection >= 0 && m_selection < (int)m_items.size()) ? m_items[m_selection] : _L("No device found");
        gc->SetFont(GetFont(), wxColour(0x2b, 0x1d, 0x14));
        double tw = 0, th = 0;
        gc->GetTextExtent(text, &tw, &th);
        gc->DrawText(text, text_x, (r.height - th) / 2.0);
        const double ax = r.x + r.width - 24, ay = r.y + r.height / 2.0 - 2;
        gc->SetPen(wxPen(wxColour(0x6e, 0x5a, 0x4b), 1.5));
        gc->StrokeLine(ax, ay, ax + 4, ay + 4);
        gc->StrokeLine(ax + 4, ay + 4, ax + 8, ay);
    }

    std::vector<wxString> m_items;
    int  m_selection { -1 };
    bool m_with_printer { true };
    bool m_hover { false };
};

class ArtisanSwatch : public wxControl
{
public:
    ArtisanSwatch(wxWindow *parent, int size, bool ring)
        : wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE), m_size(size), m_ring(ring)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetMinSize(FromDIP(wxSize(size, size)));
        Bind(wxEVT_PAINT, &ArtisanSwatch::on_paint, this);
    }
    void set_color(const wxColour &color) { m_color = color; Refresh(); }
protected:
    wxSize DoGetBestSize() const override { return FromDIP(wxSize(m_size, m_size)); }
private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : wxColour(255, 249, 242)));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const wxRect r = GetClientRect();
        gc->SetBrush(wxBrush(m_color));
        gc->SetPen(wxPen(wxColour(0, 0, 0, 30), 1));
        gc->DrawEllipse(0.5, 0.5, r.width - 1, r.height - 1);
        if (m_ring) {
            gc->SetBrush(*wxTRANSPARENT_BRUSH);
            gc->SetPen(wxPen(wxColour(255, 255, 255, 180), 2));
            const double inset = m_size >= 20 ? 3 : 2;
            gc->DrawEllipse(inset, inset, r.width - inset * 2, r.height - inset * 2);
        }
    }
    wxColour m_color { 220, 220, 220 };
    int      m_size;
    bool     m_ring;
};

class ArtisanSwitch : public wxControl
{
public:
    ArtisanSwitch(wxWindow *parent) : wxControl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE)
    {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetCursor(wxCursor(wxCURSOR_HAND));
        SetMinSize(FromDIP(wxSize(42, 24)));
        Bind(wxEVT_PAINT, &ArtisanSwitch::on_paint, this);
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent &) { m_hover = true; Refresh(); });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent &) { m_hover = false; Refresh(); });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent &) {
            if (!IsEnabled()) return;
            m_value = !m_value;
            Refresh();
            wxCommandEvent evt(wxEVT_CHECKBOX, GetId());
            evt.SetEventObject(this);
            evt.SetInt(m_value ? 1 : 0);
            GetEventHandler()->ProcessEvent(evt);
        });
    }
    bool value() const { return m_value; }
    void set_value(bool value) { m_value = value; Refresh(); }
protected:
    wxSize DoGetBestSize() const override { return FromDIP(wxSize(42, 24)); }
private:
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent() ? GetParent()->GetBackgroundColour() : wxColour(255, 249, 242)));
        dc.Clear();
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(dc));
        if (!gc) return;
        const wxRect r = GetClientRect();
        wxColour track = !IsEnabled() ? wxColour(0xd6, 0xc5, 0xb3)
                                      : (m_value ? wxColour(0xa9, 0x54, 0x2a) : wxColour(0xcd, 0xb9, 0xa6));
        if (m_hover && IsEnabled())
            track = track.ChangeLightness(108);
        gc->SetBrush(wxBrush(track));
        gc->SetPen(*wxTRANSPARENT_PEN);
        gc->DrawRoundedRectangle(r.x + 0.5, r.y + 0.5, r.width - 1, r.height - 1, r.height / 2.0);
        const double knob = r.height - 6;
        const double x = m_value ? (r.width - knob - 3) : 3;
        gc->SetBrush(wxBrush(wxColour(255, 249, 242)));
        gc->DrawEllipse(x, 3, knob, knob);
    }
    bool m_value { false };
    bool m_hover { false };
};

namespace {

constexpr const char *kStoreSection = "artisan";
constexpr const char *kStoreKey     = "devices";

wxString utf8(const std::string &s) { return wxString::FromUTF8(s); }

std::string sanitize_name(std::string name)
{
    for (char &c : name) {
        if (c == '<' || c == '>' || c == ':' || c == '"' || c == '/' || c == '\\' || c == '|' || c == '?' || c == '*')
            c = '_';
    }
    if (name.empty())
        name = "artisan_job";
    return name;
}

std::string short_name(const wxString &name)
{
    return name.IsEmpty() ? "plate" : name.utf8_string();
}

wxString status_state_label(const Artisan::Status &s)
{
    if (s.state == "printing")
        return wxString::Format(_L("Printing %d%%"), (int)std::lround(s.progress * 100.f));
    if (s.state == "paused")
        return _L("Paused");
    if (s.state == "leveling")
        return _L("Leveling…");
    if (s.state == "calibrating")
        return _L("Calibrating…");
    if (s.state == "error" || s.emergency)
        return _L("Device error / E-stop");
    if (s.state == "complete")
        return _L("Just finished");
    if (s.state == "standby" || s.state.empty())
        return _L("Idle");
    return utf8(s.state);
}

std::string color_label(const std::string &color)
{
    // The screen registers colors as RGBA/hex. Show the actual value instead
    // of a localized color name, otherwise a custom spool has no meaningful
    // label and the reported color can silently drift from the screen.
    const std::string c = Artisan::normalize_color(color);
    if (c.size() >= 6)
        return "#" + c.substr(0, 6);
    return "—";
}
wxColour color_from_rgba(const std::string &color)
{
    const std::string s = Artisan::normalize_color(color);
    if (s.size() < 6)
        return wxColour(220, 220, 220);
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    return wxColour(hex(s[0]) * 16 + hex(s[1]), hex(s[2]) * 16 + hex(s[3]), hex(s[4]) * 16 + hex(s[5]));
}

wxBitmap thumbnail_bitmap(const ThumbnailData &data, int size)
{
    if (!data.is_valid() || data.width == 0 || data.height == 0 || data.pixels.size() < (size_t)data.width * data.height * 4)
        return wxBitmap();
    std::vector<unsigned char> rgb((size_t)data.width * data.height * 3);
    std::vector<unsigned char> alpha((size_t)data.width * data.height, 255);
    for (size_t i = 0; i < (size_t)data.width * data.height; ++i) {
        rgb[i * 3]     = data.pixels[i * 4];
        rgb[i * 3 + 1] = data.pixels[i * 4 + 1];
        rgb[i * 3 + 2] = data.pixels[i * 4 + 2];
        alpha[i]       = data.pixels[i * 4 + 3];
    }
    // static_data=true: wxImage must not free() the std::vector buffers.
    wxImage image((int)data.width, (int)data.height, rgb.data(), alpha.data(), true);
    if (!image.IsOk())
        return wxBitmap();
    // ThumbnailData comes from glReadPixels: its origin is bottom-left.
    wxImage flipped = image.Mirror(false);
    return wxBitmap(flipped.Scale(size, size, wxIMAGE_QUALITY_HIGH));
}

class AddDeviceDialog : public wxDialog
{
public:
    AddDeviceDialog(wxWindow *parent, const std::vector<Artisan::Device> &devices)
        : wxDialog(parent, wxID_ANY, _L("Device"), wxDefaultPosition, wxDefaultSize), m_devices(devices)
    {
        auto *root = new wxBoxSizer(wxVERTICAL);
        auto *top = new wxBoxSizer(wxHORIZONTAL);
        m_discover = new wxButton(this, wxID_ANY, _L("Discover devices"));
        m_new = new wxButton(this, wxID_ANY, _L("New device"));
        top->Add(m_discover, 0, wxRIGHT, FromDIP(8));
        top->Add(m_new, 0);
        top->AddStretchSpacer(1);
        root->Add(top, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(14));

        m_list = new wxListBox(this, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(560, 170)),
                              0, nullptr, wxLB_SINGLE | wxLB_NEEDED_SB);
        root->Add(m_list, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(14));

        auto *grid = new wxFlexGridSizer(2, FromDIP(8), FromDIP(8));
        grid->AddGrowableCol(1, 1);
        grid->Add(new wxStaticText(this, wxID_ANY, _L("Device name")), 0, wxALIGN_CENTER_VERTICAL);
        m_name = new wxTextCtrl(this, wxID_ANY, "");
        grid->Add(m_name, 1, wxEXPAND);
        grid->Add(new wxStaticText(this, wxID_ANY, _L("IP / hostname")), 0, wxALIGN_CENTER_VERTICAL);
        m_host = new wxTextCtrl(this, wxID_ANY, "");
        grid->Add(m_host, 1, wxEXPAND);
        grid->Add(new wxStaticText(this, wxID_ANY, _L("API Key")), 0, wxALIGN_CENTER_VERTICAL);
        m_key = new wxTextCtrl(this, wxID_ANY, "", wxDefaultPosition, wxDefaultSize, wxTE_PASSWORD);
        grid->Add(m_key, 1, wxEXPAND);
        root->Add(grid, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(14));

        m_status = new wxStaticText(this, wxID_ANY, "");
        m_status->SetForegroundColour(wxColour(94, 74, 59));
        root->Add(m_status, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(12));

        auto *actions = new wxBoxSizer(wxHORIZONTAL);
        m_delete = new wxButton(this, wxID_ANY, _L("Delete device"));
        m_save = new wxButton(this, wxID_ANY, _L("Save"));
        m_close = new wxButton(this, wxID_ANY, _L("Close"));
        actions->Add(m_delete, 0);
        actions->AddStretchSpacer(1);
        actions->Add(m_save, 0, wxRIGHT, FromDIP(8));
        actions->Add(m_close, 0);
        root->Add(actions, 0, wxEXPAND | wxALL, FromDIP(14));

        m_discover->Bind(wxEVT_BUTTON, &AddDeviceDialog::on_discover, this);
        m_new->Bind(wxEVT_BUTTON, &AddDeviceDialog::on_new, this);
        m_save->Bind(wxEVT_BUTTON, &AddDeviceDialog::on_save, this);
        m_delete->Bind(wxEVT_BUTTON, &AddDeviceDialog::on_delete, this);
        m_close->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { EndModal(wxID_OK); });
        m_list->Bind(wxEVT_LISTBOX, &AddDeviceDialog::on_select, this);

        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent &) { EndModal(wxID_OK); });
        refresh_list();
        SetSizerAndFit(root);
        SetMinSize(FromDIP(wxSize(600, 470)));
        CentreOnParent();
    }

    std::vector<Artisan::Device> devices() const { return m_devices; }

private:
    void refresh_list()
    {
        const int selected = m_list->GetSelection();
        wxArrayString items;
        for (const auto &d : m_devices) {
            wxString line = utf8(d.name.empty() ? d.ip : d.name) + "  ·  " + utf8(d.ip);
            line += d.api_key.empty() ? _L("  · Key required") : _L("  · Saved");
            if (d.online)
                line += _L("  · Online");
            items.Add(line);
        }
        m_list->Freeze();
        m_list->Set(items);
        if (selected >= 0 && selected < (int)m_devices.size())
            m_list->SetSelection(selected);
        m_list->Thaw();
        m_delete->Enable(m_list->GetSelection() != wxNOT_FOUND);
    }

    void load_fields()
    {
        const int i = m_list->GetSelection();
        if (i < 0 || i >= (int)m_devices.size())
            return;
        const Artisan::Device &d = m_devices[i];
        m_name->SetValue(utf8(d.name));
        m_host->SetValue(utf8(d.ip));
        m_key->SetValue(utf8(d.api_key));
        m_delete->Enable(true);
    }

    bool apply_fields()
    {
        const std::string host = m_host->GetValue().utf8_string();
        if (host.empty())
            return true;
        Artisan::Device d;
        if (!PrintClient::device_from_host(host, d)) {
            m_status->SetForegroundColour(wxColour(0xd0, 0x1b, 0x1b));
            m_status->SetLabel(_L("Invalid IP / hostname format"));
            return false;
        }
        if (m_name->GetValue().empty())
            d.name = d.ip;
        else
            d.name = m_name->GetValue().utf8_string();
        d.api_key = m_key->GetValue().utf8_string();

        const int selected = m_list->GetSelection();
        if (selected >= 0 && selected < (int)m_devices.size())
            d.leveling = m_devices[selected].leveling;

        {
            wxBusyCursor busy;
            Artisan::Info info;
            const Artisan::HttpError err = PrintClient::probe(d, info);
            d.online = err.ok() || (err.code != Artisan::HttpErrorCode::Network &&
                                    err.code != Artisan::HttpErrorCode::Timeout);
            if (err.ok()) {
                m_status->SetForegroundColour(wxColour(0x00, 0x67, 0x5b));
                m_status->SetLabel(_L("Device online"));
            } else {
                m_status->SetForegroundColour(wxColour(0xd0, 0x1b, 0x1b));
                m_status->SetLabel(_L("Saved, cannot connect"));
            }
        }

        if (selected >= 0 && selected < (int)m_devices.size())
            m_devices[selected] = d;
        else {
            auto it = std::find_if(m_devices.begin(), m_devices.end(), [&d](const Artisan::Device &e) { return e.ip == d.ip; });
            if (it == m_devices.end())
                m_devices.push_back(d);
            else
                *it = d;
        }
        refresh_list();
        return true;
    }

    void on_select(wxCommandEvent &) { load_fields(); }

    void on_new(wxCommandEvent &)
    {
        m_list->SetSelection(wxNOT_FOUND);
        m_name->SetValue("");
        m_host->SetValue("");
        m_key->SetValue("");
        m_name->SetFocus();
        m_delete->Enable(false);
        m_status->SetLabel("");
    }

    void on_discover(wxCommandEvent &)
    {
        wxBusyCursor busy;
        auto found = Artisan::discover_devices(900);
        for (auto &d : found) {
            auto it = std::find_if(m_devices.begin(), m_devices.end(), [&d](const Artisan::Device &e) { return e.ip == d.ip; });
            if (it == m_devices.end()) {
                m_devices.push_back(d);
            } else {
                it->name = d.name.empty() ? it->name : d.name;
                it->model = d.model;
                it->online = true;
            }
        }
        refresh_list();
        m_status->SetForegroundColour(wxColour(0x5e, 0x4a, 0x3b));
        m_status->SetLabel(wxString::Format(_L("Found %d device(s)"), (int)found.size()));
    }

    void on_save(wxCommandEvent &) { apply_fields(); }

    void on_delete(wxCommandEvent &)
    {
        const int i = m_list->GetSelection();
        if (i < 0 || i >= (int)m_devices.size())
            return;
        const wxString name = utf8(m_devices[i].name.empty() ? m_devices[i].ip : m_devices[i].name);
        if (wxMessageBox(wxString::Format(_L("Delete device \"%s\"?"), name), _L("Delete device"),
                         wxYES_NO | wxICON_QUESTION, this) != wxYES)
            return;
        m_devices.erase(m_devices.begin() + i);
        refresh_list();
        m_name->SetValue("");
        m_host->SetValue("");
        m_key->SetValue("");
        m_status->SetLabel("");
    }

    std::vector<Artisan::Device> m_devices;
    wxListBox   *m_list { nullptr };
    wxButton    *m_discover { nullptr };
    wxButton    *m_new { nullptr };
    wxButton    *m_save { nullptr };
    wxButton    *m_delete { nullptr };
    wxButton    *m_close { nullptr };
    wxTextCtrl  *m_name { nullptr };
    wxTextCtrl  *m_host { nullptr };
    wxTextCtrl  *m_key { nullptr };
    wxStaticText *m_status { nullptr };
};
} // namespace

ArtisanPrintDialog::ArtisanPrintDialog(Plater *plater, int plate_idx, bool all_plates)
    : DPIDialog(wxGetApp().plater(), wxID_ANY, _L("Send to Printer"), wxDefaultPosition, wxDefaultSize,
                wxCAPTION | wxCLOSE_BOX)
    , m_plater(plater)
    , m_all_plates(all_plates)
{
    SetFont(wxGetApp().normal_font());
    SetBackgroundColour(*wxWHITE);
    m_initial_plate = plate_idx > 0 ? plate_idx : (plate_idx == PLATE_CURRENT_IDX ? -1 : -1);
    build_ui();
    load_plates();
    load_devices();
    run_discovery();
    update_ui();

    BOOST_LOG_TRIVIAL(warning) << "Artisan print dialog opened; status polling every 2000 ms";
    m_timer = new wxTimer(this);
    Bind(wxEVT_TIMER, &ArtisanPrintDialog::on_timer, this);
    m_timer->Start(2000);
    m_post_timer = new wxTimer(this);
    Bind(wxEVT_TIMER, &ArtisanPrintDialog::on_post_timer, this, m_post_timer->GetId());

    Bind(wxEVT_CLOSE_WINDOW, &ArtisanPrintDialog::on_close, this);
    Layout();
    Fit();
    wxSize fixed = GetSize();
    fixed.x = FromDIP(900);
    SetSize(fixed);
    SetMinSize(fixed);
    SetMaxSize(fixed);

    CentreOnParent();
    if (m_device_idx >= 0)
        probe_current();
}

ArtisanPrintDialog::~ArtisanPrintDialog()
{
    m_closing = true;
    if (m_timer) {
        m_timer->Stop();
        m_timer->SetOwner(nullptr);
        delete m_timer;
        m_timer = nullptr;
    }
    if (m_post_timer) {
        m_post_timer->Stop();
        m_post_timer->SetOwner(nullptr);
        delete m_post_timer;
        m_post_timer = nullptr;
    }
    if (m_cancel_flag)
        m_cancel_flag->store(true);
}

void ArtisanPrintDialog::on_dpi_changed(const wxRect & /*suggested_rect*/)
{
    Layout();
    Fit();
    Refresh();
}

void ArtisanPrintDialog::build_ui()
{
    const wxColour bg(246, 239, 230);
    const wxColour surface(255, 249, 242);
    const wxColour surface2(239, 229, 217);
    const wxColour line(231, 217, 200);
    const wxColour line_strong(205, 185, 166);
    const wxColour text(43, 29, 20);
    const wxColour muted(94, 74, 59);
    const wxColour primary(169, 84, 42);
    const wxColour primary_action(138, 63, 31);
    const wxColour primary_soft(243, 226, 214);
    const wxColour primary_ink(90, 42, 18);
    const wxColour warning(180, 83, 9);
    const wxColour warning_soft(255, 243, 235);
    const wxColour danger(208, 27, 27);

    SetBackgroundColour(bg);
    SetForegroundColour(text);

    auto *root = new wxBoxSizer(wxVERTICAL);



    auto *device_row = new wxBoxSizer(wxHORIZONTAL);
    auto *dev_label = new wxStaticText(this, wxID_ANY, _L("Device"));
    dev_label->SetForegroundColour(muted);
    dev_label->SetBackgroundColour(bg);
    device_row->Add(dev_label, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
    m_device_choice = new ArtisanSelectField(this, true);
    m_device_choice->Bind(wxEVT_CHOICE, &ArtisanPrintDialog::on_device_changed, this);
    device_row->Add(m_device_choice, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    m_refresh_btn = new ArtisanFlatButton(this, wxID_ANY, "↻", ArtisanFlatButton::Kind::Outline, surface, primary_ink, line, 16, false);
    m_refresh_btn->SetMinSize(FromDIP(wxSize(42, 42)));
    m_refresh_btn->SetFont(m_refresh_btn->GetFont().Scaled(1.35f));
    m_refresh_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_refresh, this);
    device_row->Add(m_refresh_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(6));
    m_add_btn = new ArtisanFlatButton(this, wxID_ANY, _L("Add device"), ArtisanFlatButton::Kind::Ghost, bg, primary_ink, bg, 16, false);
    m_add_btn->SetMinSize(FromDIP(wxSize(82, 38)));
    m_add_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_add_device, this);
    device_row->Add(m_add_btn, 0, wxALIGN_CENTER_VERTICAL);
    m_device_state = new ArtisanPill(this, _L("Disconnected"), surface2, muted);
    device_row->Add(m_device_state, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(10));
    root->Add(device_row, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(20));

    m_device_meta = new wxStaticText(this, wxID_ANY, _L("Firmware —    Nozzle — / — mm"));
    m_device_meta->SetForegroundColour(muted);
    m_device_meta->SetBackgroundColour(bg);
    root->Add(m_device_meta, 0, wxLEFT | wxRIGHT | wxTOP, FromDIP(20));
    root->AddSpacer(FromDIP(14));

    auto *main_grid = new wxBoxSizer(wxHORIZONTAL);
    auto *left = new wxBoxSizer(wxVERTICAL);
    if (m_all_plates) {
        m_all_list_panel = new wxPanel(this);
        m_all_list_panel->SetBackgroundColour(bg);
        auto *all_sz = new wxBoxSizer(wxVERTICAL);
        auto *all_head = new wxBoxSizer(wxHORIZONTAL);
        auto *all_title = new wxStaticText(m_all_list_panel, wxID_ANY, _L("All plates"));
        wxFont all_font = all_title->GetFont();
        all_font.SetPointSize(all_font.GetPointSize() + 1);
        all_font.SetWeight(wxFONTWEIGHT_BOLD);
        all_title->SetFont(all_font);
        all_title->SetForegroundColour(text);
        all_title->SetBackgroundColour(bg);
        all_head->Add(all_title, 0, wxALIGN_CENTER_VERTICAL);
        all_head->AddStretchSpacer(1);
        m_all_count = new wxStaticText(m_all_list_panel, wxID_ANY, "");
        m_all_count->SetForegroundColour(muted);
        m_all_count->SetBackgroundColour(bg);
        all_head->Add(m_all_count, 0, wxALIGN_CENTER_VERTICAL);
        all_sz->Add(all_head, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
        m_all_list_sizer = new wxBoxSizer(wxVERTICAL);
        all_sz->Add(m_all_list_sizer, 1, wxEXPAND);
        m_all_list_panel->SetSizer(all_sz);
        left->Add(m_all_list_panel, 1, wxEXPAND);
    } else {
        auto *thumb_card = new ArtisanCard(this, surface, line, 16);
        thumb_card->SetMinSize(FromDIP(wxSize(220, 220)));
        auto *thumb_sz = new wxBoxSizer(wxVERTICAL);
        m_thumb = new wxStaticBitmap(thumb_card, wxID_ANY, wxBitmap(), wxDefaultPosition, FromDIP(wxSize(200, 200)));
        thumb_sz->Add(m_thumb, 0, wxALIGN_CENTER_HORIZONTAL | wxALL, FromDIP(9));
        thumb_card->SetSizer(thumb_sz);
        left->Add(thumb_card, 0, wxBOTTOM, FromDIP(10));

        auto *name_row = new wxBoxSizer(wxHORIZONTAL);
        m_plate_name = new wxStaticText(this, wxID_ANY, _L("Current plate"));
        wxFont name_font = m_plate_name->GetFont();
        name_font.SetPointSize(name_font.GetPointSize() + 1);
        name_font.SetWeight(wxFONTWEIGHT_BOLD);
        m_plate_name->SetFont(name_font);
        m_plate_name->SetForegroundColour(text);
        m_plate_name->SetBackgroundColour(bg);
        name_row->Add(m_plate_name, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
        m_plate_tag = new ArtisanPill(this, _L("Sliced"), primary_soft, primary_ink);
        name_row->Add(m_plate_tag, 0, wxALIGN_CENTER_VERTICAL);
        left->Add(name_row, 0, wxBOTTOM, FromDIP(6));

        auto *plate_stats = new wxBoxSizer(wxHORIZONTAL);
        m_plate_time_icon = new ArtisanIcon(this, ArtisanIcon::Type::Clock, muted, 14);
        plate_stats->Add(m_plate_time_icon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
        m_plate_time = new wxStaticText(this, wxID_ANY, "—");
        m_plate_time->SetForegroundColour(muted);
        m_plate_time->SetBackgroundColour(bg);
        plate_stats->Add(m_plate_time, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(14));
        m_plate_weight_icon = new ArtisanIcon(this, ArtisanIcon::Type::File, muted, 14);
        plate_stats->Add(m_plate_weight_icon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(4));
        m_plate_weight = new wxStaticText(this, wxID_ANY, "—");
        m_plate_weight->SetForegroundColour(muted);
        m_plate_weight->SetBackgroundColour(bg);
        plate_stats->Add(m_plate_weight, 0, wxALIGN_CENTER_VERTICAL);
        left->Add(plate_stats, 0, wxBOTTOM, FromDIP(8));

        m_plate_nav_ctrl = new ArtisanPlateNav(this);
        m_plate_nav_ctrl->on_step = [this](int dir) {
            if (m_plates.empty())
                return;
            const int n = (int)m_plates.size();
            m_plate_view_idx = (m_plate_view_idx + dir + n) % n;
            update_plate_info();
            update_ui();
        };
        left->Add(m_plate_nav_ctrl, 0, wxEXPAND | wxBOTTOM, FromDIP(4));
    }
    main_grid->Add(left, 0, wxRIGHT, FromDIP(20));

    auto *right = new wxBoxSizer(wxVERTICAL);
    auto *section = new wxBoxSizer(wxHORIZONTAL);
    auto *section_title = new wxStaticText(this, wxID_ANY, m_all_plates ? _L("This job") : _L("Nozzle material match"));
    wxFont section_font = section_title->GetFont();
    section_font.SetPointSize(section_font.GetPointSize() + 1);
    section_font.SetWeight(wxFONTWEIGHT_BOLD);
    section_title->SetFont(section_font);
    section_title->SetForegroundColour(text);
    section_title->SetBackgroundColour(bg);
    section->Add(section_title, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    if (m_all_plates) {
        m_start_plate_pill = new ArtisanPill(this, _L("Start plate 1"), surface2, muted);
        section->Add(m_start_plate_pill, 0, wxALIGN_CENTER_VERTICAL);
    }
    section->AddStretchSpacer(1);
    m_swap_state = new wxStaticText(this, wxID_ANY, "");
    m_swap_state->SetForegroundColour(primary_ink);
    m_swap_state->SetBackgroundColour(bg);
    m_swap_state->Hide();
    section->Add(m_swap_state, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    m_swap_btn = new ArtisanFlatButton(this, wxID_ANY, _L("Swap"), ArtisanFlatButton::Kind::Outline,
                                       primary_soft, primary_ink, primary, 12, true);
    m_swap_btn->SetMinSize(FromDIP(wxSize(90, 30)));
    m_swap_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_swap, this);
    section->Add(m_swap_btn, 0, wxALIGN_CENTER_VERTICAL);
    right->Add(section, 0, wxEXPAND | wxBOTTOM, FromDIP(8));

    if (m_all_plates) {
        m_material_title = new wxStaticText(this, wxID_ANY, _L("Plate 1 material"));
        wxFont mf = m_material_title->GetFont();
        mf.SetWeight(wxFONTWEIGHT_BOLD);
        m_material_title->SetFont(mf);
        m_material_title->SetForegroundColour(text);
        m_material_title->SetBackgroundColour(bg);
        right->Add(m_material_title, 0, wxBOTTOM, FromDIP(6));
    }

    auto *nozzles = new wxBoxSizer(wxHORIZONTAL);
    for (int i = 0; i < 2; ++i) {
        auto *card = new ArtisanCard(this, surface, line, 16);
        card->SetMinSize(FromDIP(wxSize(-1, 150)));
        m_nozzle_card[i] = card;
        auto *cs = new wxBoxSizer(wxVERTICAL);
        auto *head = new wxBoxSizer(wxHORIZONTAL);
        m_slot_title[i] = new wxStaticText(card, wxID_ANY, i == 0 ? _L("Left nozzle T0") : _L("Right nozzle T1"));
        wxFont slot_font = m_slot_title[i]->GetFont();
        slot_font.SetWeight(wxFONTWEIGHT_BOLD);
        m_slot_title[i]->SetFont(slot_font);
        m_slot_title[i]->SetForegroundColour(text);
        m_slot_title[i]->SetBackgroundColour(surface);
        head->Add(m_slot_title[i], 0, wxALIGN_CENTER_VERTICAL);
        head->AddStretchSpacer(1);
        m_slot_match[i] = new ArtisanPill(card, _L("—"), surface2, muted);
        head->Add(m_slot_match[i], 0, wxALIGN_CENTER_VERTICAL);
        cs->Add(head, 0, wxEXPAND | wxALL, FromDIP(10));

        auto *spool = new wxBoxSizer(wxHORIZONTAL);
        m_swatch[i] = new ArtisanSwatch(card, 22, true);
        spool->Add(m_swatch[i], 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
        auto *spool_text = new wxBoxSizer(wxVERTICAL);
        m_slot_type[i] = new wxStaticText(card, wxID_ANY, _L("—"));
        m_slot_type[i]->SetForegroundColour(text);
        m_slot_type[i]->SetBackgroundColour(surface);
        spool_text->Add(m_slot_type[i], 0);
        m_slot_present[i] = new wxStaticText(card, wxID_ANY, _L("Not connected"));
        m_slot_present[i]->SetForegroundColour(muted);
        m_slot_present[i]->SetBackgroundColour(surface);
        spool_text->Add(m_slot_present[i], 0, wxTOP, FromDIP(2));
        spool->Add(spool_text, 1);
        cs->Add(spool, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(10));
        cs->Add(new wxStaticLine(card), 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP | wxBOTTOM, FromDIP(10));

        auto *need = new wxBoxSizer(wxHORIZONTAL);
        m_slot_need[i] = new wxStaticText(card, wxID_ANY, _L("Slice —"));
        m_slot_need[i]->SetForegroundColour(text);
        m_slot_need[i]->SetBackgroundColour(surface);
        need->Add(m_slot_need[i], 1, wxALIGN_CENTER_VERTICAL);
        m_req_icon[i] = new ArtisanIcon(card, ArtisanIcon::Type::Warning, warning, 14);
        need->Add(m_req_icon[i], 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
        cs->Add(need, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(10));
        card->SetSizer(cs);
        nozzles->Add(card, 1, wxEXPAND | wxRIGHT, i == 0 ? FromDIP(10) : 0);
    }
    right->Add(nozzles, 0, wxEXPAND | wxBOTTOM, FromDIP(10));

    m_level_card = new ArtisanCard(this, surface2, line, 16);
    auto *level_sz = new wxBoxSizer(wxHORIZONTAL);
    auto *level_text = new wxBoxSizer(wxVERTICAL);
    auto *level_title = new wxStaticText(m_level_card, wxID_ANY, _L("Leveling before print"));
    wxFont level_font = level_title->GetFont();
    level_font.SetWeight(wxFONTWEIGHT_BOLD);
    level_title->SetFont(level_font);
    level_title->SetForegroundColour(text);
    level_title->SetBackgroundColour(surface2);
    level_text->Add(level_title, 0, wxBOTTOM, FromDIP(2));
    auto *level_desc = new wxStaticText(m_level_card, wxID_ANY, _L("Screen preheat → soak → probing, then starts automatically"));
    level_desc->SetForegroundColour(muted);
    level_desc->SetBackgroundColour(surface2);
    level_text->Add(level_desc, 0);
    level_sz->Add(level_text, 1, wxALIGN_CENTER_VERTICAL | wxALL, FromDIP(10));
    m_leveling_chk = new ArtisanSwitch(m_level_card);
    m_leveling_chk->Bind(wxEVT_CHECKBOX, &ArtisanPrintDialog::on_leveling, this);
    level_sz->Add(m_leveling_chk, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
    m_level_card->SetSizer(level_sz);
    right->Add(m_level_card, 0, wxEXPAND | wxBOTTOM, FromDIP(8));

    auto *busy_row = new wxBoxSizer(wxHORIZONTAL);
    m_busy_icon = new ArtisanIcon(this, ArtisanIcon::Type::Warning, warning, 14);
    m_busy_icon->Hide();
    busy_row->Add(m_busy_icon, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(5));
    m_busy_note = new wxStaticText(this, wxID_ANY, _L("Device busy: upload only."));
    m_busy_note->SetForegroundColour(warning);
    m_busy_note->SetBackgroundColour(bg);
    m_busy_note->Hide();
    busy_row->Add(m_busy_note, 1, wxALIGN_CENTER_VERTICAL);
    right->Add(busy_row, 0, wxEXPAND | wxTOP, FromDIP(2));

    main_grid->Add(right, 1, wxEXPAND);
    root->Add(main_grid, 1, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(20));

    m_status_text = new wxStaticText(this, wxID_ANY, _L("Ready"));
    m_status_text->SetForegroundColour(muted);
    m_status_text->SetBackgroundColour(bg);
    root->Add(m_status_text, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(20));
    m_gauge = new wxGauge(this, wxID_ANY, 100, wxDefaultPosition, FromDIP(wxSize(-1, 6)));
    m_gauge->Hide();
    root->Add(m_gauge, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, FromDIP(6));

    root->Add(new wxStaticLine(this), 0, wxEXPAND | wxTOP, FromDIP(12));
    auto *footer = new wxBoxSizer(wxHORIZONTAL);
    m_export_btn = new ArtisanFlatButton(this, wxID_ANY, m_all_plates ? _L("Export all sliced file") : _L("Export G-code file"), ArtisanFlatButton::Kind::Ghost,
                                          bg, muted, bg, 16, false);
    m_export_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_export, this);
    footer->Add(m_export_btn, 0, wxALIGN_CENTER_VERTICAL | wxALL, FromDIP(8));
    footer->AddStretchSpacer(1);
    m_footer_note = new wxStaticText(this, wxID_ANY, m_all_plates ? _L("Send = upload all plates and start selected") : _L(""));
    m_footer_note->SetForegroundColour(muted);
    m_footer_note->SetBackgroundColour(bg);
    footer->Add(m_footer_note, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(10));
    m_cancel_btn = new ArtisanFlatButton(this, wxID_ANY, _L("Cancel upload"), ArtisanFlatButton::Kind::Outline,
                                         surface, primary_ink, line_strong, 16, false);
    m_cancel_btn->SetMinSize(FromDIP(wxSize(96, 34)));
    m_cancel_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_cancel_upload, this);
    m_cancel_btn->Hide();
    footer->Add(m_cancel_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    m_upload_btn = new ArtisanFlatButton(this, wxID_ANY, _L("Upload only"), ArtisanFlatButton::Kind::Outline,
                                         surface, primary_ink, primary, 16, true);
    m_upload_btn->SetMinSize(FromDIP(wxSize(96, 34)));
    m_upload_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_upload, this);
    footer->Add(m_upload_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    m_send_btn = new ArtisanFlatButton(this, wxID_ANY, _L("Send job"), ArtisanFlatButton::Kind::Solid,
                                       primary_action, *wxWHITE, primary_action, 16, true);
    m_send_btn->SetMinSize(FromDIP(wxSize(112, 34)));
    m_send_btn->Bind(wxEVT_BUTTON, &ArtisanPrintDialog::on_send, this);
    footer->Add(m_send_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
    root->Add(footer, 0, wxEXPAND | wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(14));

    SetSizer(root);
    root->SetSizeHints(this);
}

void ArtisanPrintDialog::load_devices()
{
    m_devices.clear();
    AppConfig *cfg = wxGetApp().app_config;
    if (cfg) {
        const std::string raw = cfg->get(kStoreSection, kStoreKey);
        if (!raw.empty()) {
            try {
                auto arr = nlohmann::json::parse(raw);
                if (arr.is_array()) {
                    for (const auto &item : arr)
                        m_devices.push_back(Artisan::device_from_json(item));
                }
            } catch (...) {
            }
        }
    }
    const bool configured = cfg && !cfg->get(kStoreSection, "devices_configured").empty();
    if (m_devices.empty() && !configured && wxGetApp().preset_bundle) {
        const DynamicPrintConfig &pc = wxGetApp().preset_bundle->printers.get_edited_preset().config;
        std::string host = pc.opt_string("print_host");
        if (host.empty())
            host = pc.opt_string("print_host_webui");
        Artisan::Device d;
        if (PrintClient::device_from_host(host, d)) {
            d.name = "Artisan";
            d.api_key = pc.opt_string("printhost_apikey");
            m_devices.push_back(d);
        }
    }

    // One-time migration from the old default (leveling on) to off. After
    // this marker exists the switch is purely remembered per device.
    if (cfg && cfg->get(kStoreSection, "leveling_default_off").empty()) {
        for (auto &d : m_devices)
            d.leveling = false;
        cfg->set(kStoreSection, "leveling_default_off", "1");
        cfg->save();
    }

    std::vector<wxString> items;
    for (const auto &d : m_devices)
        items.push_back(utf8(d.name + "  ·  " + d.ip));
    m_device_choice->set_items(items);
    if (!m_devices.empty()) {
        const std::string active_ip = cfg ? cfg->get(kStoreSection, "active_ip") : std::string();
        auto active = std::find_if(m_devices.begin(), m_devices.end(),
                                   [&active_ip](const Artisan::Device &d) { return !active_ip.empty() && d.ip == active_ip; });
        m_device_idx = active == m_devices.end() ? 0 : (int)std::distance(m_devices.begin(), active);
        m_device_choice->set_selection(m_device_idx);
        m_device = m_devices[m_device_idx];
    }
}

void ArtisanPrintDialog::save_devices()
{
    AppConfig *cfg = wxGetApp().app_config;
    if (!cfg)
        return;
    nlohmann::json arr = nlohmann::json::array();
    for (const auto &d : m_devices)
        arr.push_back(nlohmann::json::parse(Artisan::device_to_json(d)));
    cfg->set(kStoreSection, kStoreKey, arr.dump());
    cfg->set(kStoreSection, "devices_configured", "1");
    cfg->set(kStoreSection, "active_ip", m_device.ip);
    cfg->save();
}

void ArtisanPrintDialog::run_discovery()
{
    wxBusyCursor wait;
    auto found = Artisan::discover_devices(700);
    bool added = false;
    for (auto &d : found) {
        auto it = std::find_if(m_devices.begin(), m_devices.end(), [&d](const Artisan::Device &e) { return e.ip == d.ip; });
        if (it == m_devices.end()) {
            m_devices.push_back(d);
            added = true;
        } else {
            it->name = d.name;
            it->model = d.model;
            it->online = true;
        }
    }
    if (added) {
        std::vector<wxString> items;
        for (const auto &d : m_devices)
            items.push_back(utf8(d.name + "  ·  " + d.ip));
        m_device_choice->set_items(items);
        if (m_device_idx < 0) {
            m_device_idx = 0;
            m_device_choice->set_selection(0);
            m_device = m_devices[0];
        } else {
            m_device_choice->set_selection(m_device_idx);
        }
        save_devices();
    }
}

void ArtisanPrintDialog::select_device(int index)
{
    if (index < 0 || index >= (int)m_devices.size())
        return;
    m_device_idx = index;
    m_device = m_devices[index];
    m_key_ok = false;
    m_online = false;
    m_status = Artisan::Status{};
    m_info = Artisan::Info{};
    m_swap_desired = false;
    m_map_supported = false;
    m_map_type = 0;
    m_leveling_chk->set_value(m_device.leveling);
    update_ui();
    probe_current();
}

void ArtisanPrintDialog::probe_current(bool quiet)
{
    if (m_probing || m_device.ip.empty())
        return;
    m_probing = true;
    if (!quiet)
        m_status_text->SetLabel(_L("Connecting…"));
    update_ui();

    Artisan::Device dev = m_device;
    wxWeakRef<ArtisanPrintDialog> weak(this);
    std::thread([weak, dev]() mutable {
        Artisan::Info info;
        Artisan::HttpError err = PrintClient::probe(dev, info);
        Artisan::Status status;
        bool map_supported = false;
        int  map_type = 0;
        if (err.ok())
            err = PrintClient::fetch_status(dev, status);
        if (err.ok())
            PrintClient::get_extruder_map(dev, map_supported, map_type);
        wxTheApp->CallAfter([weak, dev, info, status, err, map_supported, map_type]() {
            ArtisanPrintDialog *self = weak.get();
            if (!self)
                return;
            self->m_probing = false;
            if (err.ok()) {
                self->m_device = dev;
                self->m_info = info;
                self->m_status = status;
                self->m_key_ok = true;
                self->m_online = true;
                self->m_map_supported = map_supported;
                self->m_map_type = map_type;
                self->m_leveling_chk->set_value(dev.leveling);
                self->m_status_text->SetForegroundColour(wxColour(94, 74, 59));
                self->m_status_text->SetLabel(_L("Connected"));
                if (self->m_device_idx >= 0 && self->m_device_idx < (int)self->m_devices.size())
                    self->m_devices[self->m_device_idx] = dev;
                self->save_devices();
                self->update_plate_info();
                self->update_ui();
            } else {
                self->m_key_ok = false;
                self->m_online = err.code != Artisan::HttpErrorCode::Network &&
                                 err.code != Artisan::HttpErrorCode::Timeout;
                self->m_status_text->SetForegroundColour(wxColour(0xd0, 0x1b, 0x1b));
                self->m_status_text->SetLabel(self->error_text(err));
                self->update_ui();
            }
        });
    }).detach();
}

void ArtisanPrintDialog::refresh_status()
{
    if (!m_key_ok || m_probing || m_transferring || m_status_busy || m_device.ip.empty())
        return;
    m_status_busy = true;
    Artisan::Device dev = m_device;
    wxWeakRef<ArtisanPrintDialog> weak(this);
    std::thread([weak, dev]() {
        Artisan::Status status;
        Artisan::HttpError err = PrintClient::fetch_status(dev, status);
        bool map_supported = false;
        int  map_type = 0;
        if (err.ok())
            PrintClient::get_extruder_map(dev, map_supported, map_type);
        wxTheApp->CallAfter([weak, status, err, map_supported, map_type]() {
            ArtisanPrintDialog *self = weak.get();
            if (!self)
                return;
            self->m_status_busy = false;
            if (err.ok()) {
                self->m_status = status;
                self->m_map_supported = map_supported;
                self->m_map_type = map_type;
                self->m_online = true;
                self->update_plate_info();
            } else if (err.code == Artisan::HttpErrorCode::Network || err.code == Artisan::HttpErrorCode::Timeout) {
                self->m_online = false;
            }
            self->update_ui();
        });
    }).detach();
}

void ArtisanPrintDialog::load_plates()
{
    const wxColour surface(255, 249, 242);
    const wxColour line(231, 217, 200);
    const wxColour text(43, 29, 20);
    const wxColour muted(94, 74, 59);
    const wxColour primary_soft(243, 226, 214);
    const wxColour primary_ink(90, 42, 18);
    const wxColour warning(180, 83, 9);
    const wxColour warning_soft(255, 243, 235);
    m_plates.clear();
    if (!m_plater)
        return;
    PartPlateList &list = m_plater->get_partplate_list();
    for (int i = 0; i < list.get_plate_count(); ++i) {
        PartPlate *plate = list.get_plate(i);
        if (!plate || plate->empty())
            continue;
        PlateView pv;
        pv.index  = i + 1;
        pv.name   = plate->get_plate_name().empty()
                        ? wxString::Format(_L("Plate %d"), i + 1)
                        : utf8(plate->get_plate_name());
        pv.sliced = plate->is_slice_result_ready_for_print();
        // Never show stale slice data after the plate was emptied or its
        // geometry changed: only a currently valid slice result is authoritative.
        const Print *print = pv.sliced ? plate->fff_print() : nullptr;
        const PrintStatistics ps = print != nullptr ? print->print_statistics() : PrintStatistics{};
        pv.grams = pv.sliced ? ps.total_weight : 0.0;
        if (pv.sliced) {
            if (GCodeProcessorResult *res = plate->get_slice_result()) {
                pv.seconds = res->print_statistics.modes[(size_t)PrintEstimatedStatistics::ETimeMode::Normal].time;
            }
        }
        // PartPlate::config() only carries per-plate overrides; filament type/color
        // and density come from the full typed PrintConfig of the sliced print.
        const PrintConfig *pc = print ? &print->config() : nullptr;
        const DynamicPrintConfig *pc_dyn = (print || !pv.sliced) ? nullptr : plate->config();
        const ConfigOptionStrings *types  = pc ? &pc->filament_type : (pc_dyn ? pc_dyn->option<ConfigOptionStrings>("filament_type") : nullptr);
        const ConfigOptionStrings *colors = pc ? &pc->filament_colour : (pc_dyn ? pc_dyn->option<ConfigOptionStrings>("filament_colour") : nullptr);
        const ConfigOptionFloats  *dias   = pc ? &pc->nozzle_diameter : (pc_dyn ? pc_dyn->option<ConfigOptionFloats>("nozzle_diameter") : nullptr);
        const ConfigOptionFloats  *dens   = pc ? &pc->filament_density : (pc_dyn ? pc_dyn->option<ConfigOptionFloats>("filament_density") : nullptr);
        if (dias) {
            for (float d : dias->values)
                pv.diameters.push_back(d);
        }
        for (const auto &kv : ps.filament_stats) {
            Artisan::FilamentUse f;
            f.extruder = (int)kv.first;
            // PrintStatistics::filament_stats is volume in mm^3, not grams.
            const double density = (dens && f.extruder < (int)dens->values.size() && dens->values[f.extruder] > 0.0)
                                       ? dens->values[f.extruder] : 1.24;
            f.grams = kv.second * density / 1000.0;
            if (types && f.extruder < (int)types->values.size())
                f.type = types->values[f.extruder];
            if (colors && f.extruder < (int)colors->values.size())
                f.color = colors->values[f.extruder];
            pv.filaments.push_back(f);
        }
        if (pv.filaments.empty() && types && pv.sliced) {
            for (int k = 0; k < std::min<int>(2, (int)types->values.size()); ++k) {
                Artisan::FilamentUse f;
                f.extruder = k;
                f.type     = types->values[k];
                if (colors && k < (int)colors->values.size())
                    f.color = colors->values[k];
                pv.filaments.push_back(f);
            }
        }
        pv.thumb = thumbnail_bitmap(plate->thumbnail_data, FromDIP(200));
        m_plates.push_back(std::move(pv));
    }

    int wanted = m_initial_plate > 0 ? m_initial_plate : m_plater->get_partplate_list().get_curr_plate_index() + 1;
    m_plate_view_idx = 0;
    for (int i = 0; i < (int)m_plates.size(); ++i) {
        if (m_plates[i].index == wanted) {
            m_plate_view_idx = i;
            break;
        }
    }
    if (!m_plates.empty())
        m_plate_view_idx = std::max(0, std::min(m_plate_view_idx, (int)m_plates.size() - 1));

    if (m_all_plates) {
        if (m_all_list_sizer) {
            m_all_list_sizer->Clear(true);
            m_all_plate_cards.clear();
            int sliced_count = 0;
            for (int i = 0; i < (int)m_plates.size(); ++i) {
                const PlateView &p = m_plates[i];
                if (p.sliced) ++sliced_count;
                auto *card = new ArtisanCard(m_all_list_panel, surface, line, 12);
                card->SetMinSize(FromDIP(wxSize(-1, 62)));
                auto *row = new wxBoxSizer(wxHORIZONTAL);
                auto *txt = new wxBoxSizer(wxVERTICAL);
                auto *name = new wxStaticText(card, wxID_ANY, wxString::Format(_L("Plate %d · %s"), p.index, p.name));
                name->SetForegroundColour(text);
                name->SetBackgroundColour(surface);
                wxFont nf = name->GetFont();
                nf.SetWeight(wxFONTWEIGHT_BOLD);
                name->SetFont(nf);
                txt->Add(name, 0);
                auto *sub = new wxStaticText(card, wxID_ANY, wxString::Format("%s · %s", utf8(Artisan::format_duration(p.seconds)), utf8(Artisan::format_weight(p.grams))));
                sub->SetForegroundColour(muted);
                sub->SetBackgroundColour(surface);
                txt->Add(sub, 0, wxTOP, FromDIP(2));
                row->Add(txt, 1, wxALIGN_CENTER_VERTICAL | wxALL, FromDIP(10));
                card->SetSizer(row);
                auto pick = [this, i](wxMouseEvent &) {
                    m_plate_view_idx = i;
                    update_plate_info();
                    update_ui();
                };
                card->Bind(wxEVT_LEFT_UP, pick);
                name->Bind(wxEVT_LEFT_UP, pick);
                sub->Bind(wxEVT_LEFT_UP, pick);
                m_all_list_sizer->Add(card, 0, wxEXPAND | wxBOTTOM, FromDIP(8));
                m_all_plate_cards.push_back(card);
            }
            if (m_all_count)
                m_all_count->SetLabel(wxString::Format(_L("%d plates · %d sliced"), (int)m_plates.size(), sliced_count));
            m_all_list_panel->Layout();
        }
    } else if (m_plate_choice) {
        std::vector<wxString> plate_items;
        for (const auto &p : m_plates)
            plate_items.push_back(p.name + (p.sliced ? wxString() : _L(" (not sliced)")));
        m_plate_choice->set_items(plate_items);
        if (!m_plates.empty())
            m_plate_choice->set_selection(m_plate_view_idx);
    }
    update_plate_info();
}

void ArtisanPrintDialog::update_plate_info()
{
    if (m_plate_view_idx < 0 || m_plate_view_idx >= (int)m_plates.size())
        return;
    const PlateView &p = m_plates[m_plate_view_idx];
    const wxColour kText(38, 46, 48);
    const wxColour kMuted(107, 106, 106);
    const wxColour kGood(94, 122, 74);
    const wxColour kBad(208, 27, 27);
    const wxColour kWarn(180, 83, 9);
    const wxColour kGoodSoft(237, 242, 230);
    const wxColour kBadSoft(253, 232, 232);
    const wxColour kWarnSoft(255, 243, 235);

    if (m_plate_name) m_plate_name->SetLabel(p.name);
    if (m_plate_tag) {
        m_plate_tag->set_text(p.sliced ? _L("Sliced") : _L("Not sliced"));
        m_plate_tag->set_colors(p.sliced ? wxColour(243, 226, 214) : kBadSoft,
                                p.sliced ? wxColour(90, 42, 18) : kBad);
    }
    if (m_plate_time) m_plate_time->SetLabel(p.sliced ? utf8(Artisan::format_duration(p.seconds)) : wxString("—"));
    if (m_plate_weight) m_plate_weight->SetLabel(p.sliced ? utf8(Artisan::format_weight(p.grams)) : wxString("—"));
    if (m_plate_nav_ctrl) {
        m_plate_nav_ctrl->set_text(wxString::Format(_L("Plate %d / %d"), p.index, (int)m_plates.size()));
        m_plate_nav_ctrl->set_can_step(m_plates.size() > 1, m_plates.size() > 1);
    }
    if (m_thumb) {
        if (p.thumb.IsOk())
            m_thumb->SetBitmap(p.thumb);
        else
            m_thumb->SetBitmap(wxBitmap());
    }
    if (m_start_plate_pill)
        m_start_plate_pill->set_text(wxString::Format(_L("Start plate %d"), p.index));
    if (m_material_title)
        m_material_title->SetLabel(wxString::Format(_L("Plate %d material"), p.index));
    for (int i = 0; i < (int)m_all_plate_cards.size(); ++i) {
        const bool sel = i == m_plate_view_idx;
        m_all_plate_cards[i]->set_surface(sel ? wxColour(243, 226, 214) : wxColour(255, 249, 242),
                                         sel ? wxColour(169, 84, 42) : wxColour(231, 217, 200));
    }

    bool any_color_mismatch = false;
    bool hard = false;
    std::string current[2];
    for (int i = 0; i < 2; ++i) {
        const Artisan::Slot *slot = i < (int)m_status.slots.size() ? &m_status.slots[i] : nullptr;
        const Artisan::FilamentUse *want = nullptr;
        const int want_slot = m_swap_desired ? (1 - i) : i;
        for (const auto &f : p.filaments)
            if (f.extruder == want_slot)
                want = &f;

        const float device_dia = i < (int)m_info.nozzle_diameters.size() ? m_info.nozzle_diameters[i] : 0.f;
        const float file_dia   = i < (int)p.diameters.size() ? p.diameters[i] : 0.f;

        if (slot) {
            current[i] = color_label(slot->color);
            const std::string type = slot->type.empty() ? _L("UNKNOWN").utf8_string() : slot->type;
            m_slot_type[i]->SetLabel(utf8(type + " " + current[i]));
            m_slot_present[i]->SetLabel(slot->present ? _L("Loaded") : _L("No filament"));
            m_slot_present[i]->SetForegroundColour(slot->present ? kMuted : kBad);
            m_swatch[i]->set_color(slot->color_known() ? color_from_rgba(slot->color) : wxColour(220, 220, 220));
        } else {
            current[i] = "—";
            m_slot_type[i]->SetLabel(_L("Unread"));
            m_slot_present[i]->SetLabel(_L("Not connected"));
            m_slot_present[i]->SetForegroundColour(kMuted);
            m_swatch[i]->set_color(wxColour(220, 220, 220));
        }

        if (want) {
            m_slot_need[i]->SetLabel(wxString::Format(_L("Slice %s / %.1fg"), utf8(want->type.empty() ? _L("UNKNOWN").utf8_string() : want->type),
                                                      want->grams));
            m_slot_need[i]->Wrap(FromDIP(250));
            if (m_req_icon[i]) m_req_icon[i]->Show();
        } else {
            m_slot_need[i]->SetLabel(_L("Slice not used"));
            m_slot_need[i]->Wrap(FromDIP(250));
            if (m_req_icon[i]) m_req_icon[i]->Hide();
        }

        if (slot && want) {
            Artisan::SlotMatch match = Artisan::match_slot(*slot, *want, device_dia, file_dia);
            wxString label;
            wxColour colour = kMuted, card_bg(255, 249, 242), border(231, 217, 200), badge_bg(239, 229, 217);
            if (want->type.empty()) {
                label = _L("Slice type unreadable"); colour = kWarn; card_bg = kWarnSoft; border = wxColour(255, 204, 128); badge_bg = kWarnSoft; hard = true;
            } else if (!match.present) {
                label = _L("Missing filament"); colour = kBad; card_bg = kBadSoft; border = wxColour(245, 181, 181); badge_bg = kBadSoft; hard = true;
            } else if (!match.type_ok) {
                label = _L("Type mismatch"); colour = kBad; card_bg = kBadSoft; border = wxColour(245, 181, 181); badge_bg = kBadSoft; hard = true;
            } else if (!match.diameter_ok) {
                label = _L("Diameter mismatch"); colour = kBad; card_bg = kBadSoft; border = wxColour(245, 181, 181); badge_bg = kBadSoft; hard = true;
            } else if (!match.color_ok) {
                label = _L("Color mismatch"); colour = kWarn; card_bg = kWarnSoft; border = wxColour(255, 204, 128); badge_bg = kWarnSoft; any_color_mismatch = true;
            } else {
                label = _L("Match"); colour = kGood; card_bg = kGoodSoft; border = wxColour(191, 206, 173); badge_bg = kGoodSoft;
            }
            if (m_req_icon[i]) {
                m_req_icon[i]->set_type((hard || any_color_mismatch) ? ArtisanIcon::Type::Warning : ArtisanIcon::Type::Check);
                m_req_icon[i]->set_color(colour);
            }
            m_slot_match[i]->set_text(label);
            m_slot_match[i]->set_colors(badge_bg, colour);
            if (m_nozzle_card[i])
                m_nozzle_card[i]->set_surface(card_bg, border);
        } else {
            m_slot_match[i]->set_text(_L("—"));
            m_slot_match[i]->set_colors(wxColour(239, 229, 217), kMuted);
            if (m_nozzle_card[i])
                m_nozzle_card[i]->set_surface(wxColour(255, 249, 242), wxColour(231, 217, 200));
        }
        Layout();
    }

    m_swap_btn->Enable(m_status.idle() && !m_transferring && !m_post_closing);
    m_swap_btn->set_label_text(m_swap_desired ? _L("Undo swap") : _L("Swap"));
    m_swap_btn->SetToolTip(hard ? _L("Swap only changes the mapping; it cannot fix type/missing/diameter issues.")
                                : _L("Swap left/right nozzle mapping before start"));
    if (m_swap_state) {
        m_swap_state->SetLabel(m_swap_desired ? _L("Swapped, applied before start") : "");
        m_swap_state->Show(m_swap_desired);
    }
    Layout();
}

bool ArtisanPrintDialog::material_hard_blocked() const
{
    if (m_plate_view_idx < 0 || m_plate_view_idx >= (int)m_plates.size())
        return true;
    const PlateView &p = m_plates[m_plate_view_idx];
    for (int i = 0; i < 2; ++i) {
        const Artisan::FilamentUse *want = nullptr;
        const int want_slot = m_swap_desired ? (1 - i) : i;
        for (const auto &f : p.filaments)
            if (f.extruder == want_slot)
                want = &f;
        const Artisan::Slot *slot = i < (int)m_status.slots.size() ? &m_status.slots[i] : nullptr;
        if (want && want->type.empty())
            return true;
        if (want && slot) {
            const float device_dia = i < (int)m_info.nozzle_diameters.size() ? m_info.nozzle_diameters[i] : 0.f;
            const float file_dia   = i < (int)p.diameters.size() ? p.diameters[i] : 0.f;
            if (Artisan::match_slot(*slot, *want, device_dia, file_dia).hard_blocked())
                return true;
        }
    }
    return false;
}

void ArtisanPrintDialog::update_ui()
{
    if (!m_device_choice)
        return;
    const bool connected = m_online && m_key_ok;
    if (!m_online) {
        m_device_state->set_text(_L("Offline"));
        m_device_state->set_colors(wxColour(239, 229, 217), wxColour(94, 74, 59));
    } else if (!m_key_ok) {
        m_device_state->set_text(_L("Key unverified"));
        m_device_state->set_colors(wxColour(255, 243, 235), wxColour(180, 83, 9));
    } else if (m_status.state == "leveling" || m_status.state == "calibrating") {
        m_device_state->set_text(status_state_label(m_status));
        m_device_state->set_colors(wxColour(255, 243, 235), wxColour(180, 83, 9));
    } else {
        m_device_state->set_text(status_state_label(m_status));
        m_device_state->set_colors(wxColour(237, 242, 230), wxColour(94, 122, 74));
    }

    if (m_device_meta) {
        std::string nozzle;
        for (size_t i = 0; i < m_info.nozzle_diameters.size(); ++i) {
            if (!nozzle.empty()) nozzle += " / ";
            char buf[16];
            std::snprintf(buf, sizeof(buf), "%.1f", m_info.nozzle_diameters[i]);
            nozzle += buf;
        }
        if (nozzle.empty()) nozzle = "—";
        m_device_meta->SetLabel(wxString::Format(_L("Firmware %s    Nozzle %s mm"),
                                                 utf8(m_info.fw_version.empty() ? "—" : m_info.fw_version),
                                                 utf8(nozzle)));
    }

    const bool sliced = m_plate_view_idx >= 0 && m_plate_view_idx < (int)m_plates.size() && m_plates[m_plate_view_idx].sliced;
    const bool idle   = m_status.idle();
    const bool hard   = material_hard_blocked();
    // A screen without S1/S5 cannot consume .gcode.3mf or a 1-based plate; do not
    // silently fall back to the old U1/plain-gcode path from this dialog.
    const bool supports_plate = connected && m_info.capabilities.orca_3mf && m_info.capabilities.plate_start;
    const bool can_upload = supports_plate && sliced && !m_transferring && !m_post_closing;
    const bool can_send   = can_upload && idle && !hard;

    m_export_btn->Enable(sliced && !m_transferring && !m_post_closing);
    m_upload_btn->Enable(can_upload);
    m_send_btn->Enable(can_send);
    m_swap_btn->Enable(connected && idle && !m_transferring && !m_post_closing);
    m_swap_btn->set_label_text(m_swap_desired ? _L("Undo swap") : _L("Swap"));
    m_swap_btn->SetToolTip(hard ? _L("Swap only changes the mapping; it cannot fix type/missing/diameter issues.")
                                : _L("Swap left/right nozzle mapping before start"));
    m_leveling_chk->Enable(!m_transferring && m_info.capabilities.preprint_leveling);
    m_leveling_chk->SetToolTip(m_info.capabilities.preprint_leveling
                                   ? _L("Screen preheat/soak/probing, then starts automatically")
                                   : _L("The screen does not support pre-print leveling."));
    if (connected && !supports_plate)
        m_status_text->SetLabel(_L("The screen does not support 3mf/per-plate start. Update it before sending."));
    if (!m_info.capabilities.preprint_leveling)
        m_leveling_chk->set_value(false);

    if (m_busy_note) {
        if (connected && !idle && !m_post_closing) {
            m_busy_note->SetLabel(wxString::Format(_L("Device busy (%s): upload only."),
                                                   status_state_label(m_status)));
            m_busy_note->Show();
            if (m_busy_icon) m_busy_icon->Show();
        } else {
            m_busy_note->Hide();
            if (m_busy_icon) m_busy_icon->Hide();
        }
    }
    if (m_footer_note)
        m_footer_note->SetLabel(m_all_plates ? _L("Send = upload all plates and start selected") : _L("Send = upload and start printing"));

    if (m_transferring) {
        m_upload_btn->Hide();
        m_send_btn->Hide();
        m_cancel_btn->Show();
        m_gauge->Show();
    } else {
        m_upload_btn->Show();
        m_send_btn->Show();
        m_cancel_btn->Hide();
        m_gauge->Hide();
    }
    Layout();
}

void ArtisanPrintDialog::on_device_changed(wxCommandEvent &e)
{
    select_device(m_device_choice->selection());
}

void ArtisanPrintDialog::on_refresh(wxCommandEvent &)
{
    run_discovery();
    if (m_device_idx >= 0)
        probe_current();
}

void ArtisanPrintDialog::on_add_device(wxCommandEvent &)
{
    const std::string previous_ip = m_device.ip;
    AddDeviceDialog dlg(this, m_devices);
    if (dlg.ShowModal() != wxID_OK)
        return;

    m_devices = dlg.devices();
    std::vector<wxString> items;
    for (const auto &d : m_devices)
        items.push_back(utf8(d.name + "  ·  " + d.ip));
    m_device_choice->set_items(items);

    if (m_devices.empty()) {
        m_device_idx = -1;
        m_device = Artisan::Device{};
        m_key_ok = false;
        m_online = false;
        m_device_choice->set_selection(-1);
        update_ui();
    } else {
        auto it = std::find_if(m_devices.begin(), m_devices.end(),
                               [&previous_ip](const Artisan::Device &d) { return d.ip == previous_ip; });
        m_device_idx = it == m_devices.end() ? 0 : (int)std::distance(m_devices.begin(), it);
        m_device_choice->set_selection(m_device_idx);
        m_device = m_devices[m_device_idx];
        m_key_ok = false;
        probe_current();
    }
    save_devices();
}

void ArtisanPrintDialog::on_plate_changed(wxCommandEvent &)
{
    m_plate_view_idx = m_plate_choice->selection();
    update_plate_info();
    update_ui();
}

void ArtisanPrintDialog::on_swap(wxCommandEvent &)
{
    if (!m_status.idle())
        return;
    m_swap_desired = !m_swap_desired;
    update_plate_info();
    update_ui();
}

void ArtisanPrintDialog::on_leveling(wxCommandEvent &)
{
    m_device.leveling = m_leveling_chk->value();
    for (auto &d : m_devices)
        if (d.ip == m_device.ip)
            d.leveling = m_device.leveling;
    save_devices();
}

void ArtisanPrintDialog::on_export(wxCommandEvent &)
{
    if (m_plate_view_idx < 0 || m_plate_view_idx >= (int)m_plates.size())
        return;
    const PlateView &p = m_plates[m_plate_view_idx];
    wxFileDialog dlg(this, _L("Export G-code file"), "", build_upload_name(m_all_plates),
                     "Orca project (*.gcode.3mf)|*.gcode.3mf", wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dlg.ShowModal() != wxID_OK)
        return;
    bool cancelled = false;
    if (!export_3mf_to(dlg.GetPath().utf8_string(), false, cancelled))
        wxMessageBox(_L("Export failed"), _L("Export G-code file"), wxOK | wxICON_ERROR, this);
    else
        m_status_text->SetLabel(wxString::Format(_L("Exported: %s"), p.name));
}

bool ArtisanPrintDialog::export_3mf_to(const std::string &path, bool for_send, bool &cancelled)
{
    cancelled = false;
    if (!m_plater)
        return false;
    auto cancel_flag = m_cancel_flag ? m_cancel_flag : std::make_shared<std::atomic_bool>(false);
    SaveStrategy strategy = SaveStrategy::Silence | SaveStrategy::SkipModel | SaveStrategy::WithGcode |
                            SaveStrategy::WithSliceInfo | SaveStrategy::SkipAuxiliary;
    const int plate_index = m_all_plates ? PLATE_ALL_IDX : (selected_plate_1based() - 1);
    wxBusyCursor busy;
    int result = m_plater->export_3mf(boost::filesystem::path(path), strategy, plate_index,
                                      [this, cancel_flag](int /*stage*/, int current, int total, bool &cancel) {
                                          if (cancel_flag->load()) {
                                              cancel = true;
                                              return;
                                          }
                                          if (total > 0 && m_gauge) {
                                              const int pct = std::max(0, std::min(100, current * 100 / total));
                                              m_gauge->SetValue(pct);
                                              m_status_text->SetLabel(wxString::Format(_L("Exporting… %d%%"), pct));
                                              wxYield();
                                          }
                                      });
    if (result < 0 || cancelled) {
        cancelled = cancel_flag->load();
        return false;
    }
    return true;
}

void ArtisanPrintDialog::on_upload(wxCommandEvent &) { start_transfer(true); }
void ArtisanPrintDialog::on_send(wxCommandEvent &) { start_transfer(false); }

void ArtisanPrintDialog::on_cancel_upload(wxCommandEvent &)
{
    if (m_cancel_flag)
        m_cancel_flag->store(true);
    m_status_text->SetLabel(_L("Canceling…"));
}

void ArtisanPrintDialog::start_transfer(bool upload_only)
{
    if (m_transferring || !m_online || !m_key_ok || m_plate_view_idx < 0 || m_plate_view_idx >= (int)m_plates.size())
        return;
    if (!m_info.capabilities.orca_3mf || !m_info.capabilities.plate_start) {
        m_status_text->SetForegroundColour(wxColour(0xd0, 0x1b, 0x1b));
        m_status_text->SetLabel(_L("The screen does not support 3mf/per-plate start. Update it."));
        return;
    }
    if (!upload_only && (!m_status.idle() || material_hard_blocked()))
        return;

    const PlateView &p = m_plates[m_plate_view_idx];
    const std::string temp_path =
        (boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("artisan-%%%%-%%%%-%%%%.3mf")).string();
    m_cancel_flag = std::make_shared<std::atomic_bool>(false);
    m_transferring = true;
    m_status_text->SetForegroundColour(wxColour(0x6b, 0x6a, 0x6a));
    m_status_text->SetLabel(_L("Exporting…"));
    m_gauge->SetValue(0);
    update_ui();

    bool cancelled = false;
    if (!export_3mf_to(temp_path, true, cancelled)) {
        boost::system::error_code ec;
        boost::filesystem::remove(temp_path, ec);
        m_transferring = false;
        m_status_text->SetForegroundColour(wxColour(0xd0, 0x1b, 0x1b));
        m_status_text->SetLabel(cancelled ? _L("Export canceled") : _L("Export failed"));
        update_ui();
        return;
    }

    const Artisan::Device dev = m_device;
    const bool leveling = m_leveling_chk->value();
    const bool swap = m_swap_desired;
    const int plate_api = p.index;
    const bool all = m_all_plates;
    const std::string upload_name = build_upload_name(all).utf8_string();
    auto cancel_flag = m_cancel_flag;
    wxWeakRef<ArtisanPrintDialog> weak(this);

    std::thread([weak, dev, temp_path, upload_name, upload_only, leveling, swap, plate_api, cancel_flag]() mutable {
        std::string stored = upload_name;
        Artisan::Status before_status;
        const bool before_idle = PrintClient::fetch_status(dev, before_status).ok() && before_status.idle();
        Artisan::HttpError err = PrintClient::upload(dev, temp_path, upload_name,
                                                     [weak](size_t now, size_t total) {
                                                         wxTheApp->CallAfter([weak, now, total]() {
                                                             ArtisanPrintDialog *self = weak.get();
                                                             if (!self || !self->m_gauge)
                                                                 return;
                                                             const int pct = total > 0 ? (int)(now * 100 / total) : 0;
                                                             self->m_gauge->SetValue(std::min(100, pct));
                                                             self->m_status_text->SetLabel(
                                                                 wxString::Format(_L("Uploading… %d%%"), pct));
                                                         });
                                                     },
                                                     cancel_flag.get(), stored);
        int applied_map = -1;
        if (err.ok() && !upload_only) {
            bool map_supported = false;
            int  current_map = 0;
            if (PrintClient::get_extruder_map(dev, map_supported, current_map).ok() && map_supported) {
                const int target = swap ? 1 : 0;
                if (target != current_map) {
                    if (!PrintClient::set_extruder_map(dev, target).ok()) {
                        err = Artisan::HttpError{Artisan::HttpErrorCode::MapUnsupported, 0, "map set failed", {}};
                    } else {
                        applied_map = current_map;
                    }
                }
            }
        }
        if (err.ok() && !upload_only) {
            std::string result;
            bool leveling_accepted = false;
            err = PrintClient::start(dev, stored, plate_api, leveling, result, stored, leveling_accepted);
            // The screen can accept the start and still answer 409 busy when the
            // task began just before its busy gate was refreshed (or when upload
            // itself already transitioned to printing). If the running file is
            // the one we just uploaded, this is a success, not a failed send.
            if (err.code == Artisan::HttpErrorCode::Busy) {
                Artisan::Status running;
                if (PrintClient::fetch_status(dev, running).ok()) {
                    const bool same_file = !running.filename.empty() &&
                        (running.filename == stored ||
                         (running.filename.size() > stored.size() &&
                          running.filename.compare(running.filename.size() - stored.size(), stored.size(), stored) == 0));
                    // The screen renames the uploaded .gcode.3mf to plate_N.gcode
                    // when it starts; filename equality alone is not enough. If
                    // the device was idle immediately before the upload and is
                    // now printing/paused, this start was accepted despite 409.
                    const bool started_from_idle = before_idle && running.busy();
                    if (same_file || started_from_idle) {
                        BOOST_LOG_TRIVIAL(warning) << "Artisan print/start: busy but task is already running file="
                                                   << running.filename << ", same_file=" << same_file
                                                   << ", before_idle=" << before_idle << ", treating as accepted";
                        err = Artisan::HttpError{};
                        result = "ok";
                    }
                }
            }
            if (!err.ok() && applied_map >= 0)
                PrintClient::set_extruder_map(dev, applied_map);
            if (err.ok()) {
                wxTheApp->CallAfter([weak, result, leveling, leveling_accepted, stored]() {
                    ArtisanPrintDialog *self = weak.get();
                    if (!self)
                        return;
                    self->m_transferring = false;
                    self->m_gauge->SetValue(100);
                    self->m_status_text->SetForegroundColour(wxColour(0x00, 0x79, 0x6b));
                    wxString final_message;
                    if (leveling || leveling_accepted)
                        final_message = _L("Accepted: leveling, printing starts automatically");
                    else if (result == "homing")
                        final_message = _L("Accepted: homing, printing starts automatically");
                    else
                        final_message = _L("Job sent");
                    self->m_status_text->SetLabel(final_message);
                    self->update_ui();
                    self->start_post_close(true, final_message);
                });
            } else {
                wxTheApp->CallAfter([weak, err]() {
                    ArtisanPrintDialog *self = weak.get();
                    if (!self)
                        return;
                    self->m_transferring = false;
                    self->show_error(err, _L("Send"));
                    self->update_ui();
                });
            }
        } else if (err.ok()) {
            wxTheApp->CallAfter([weak, stored]() {
                ArtisanPrintDialog *self = weak.get();
                if (!self)
                    return;
                self->m_transferring = false;
                self->m_gauge->SetValue(100);
                self->m_status_text->SetForegroundColour(wxColour(0x00, 0x79, 0x6b));
                const wxString final_message = wxString::Format(_L("Uploaded: %s (not started)"), utf8(stored));
                self->m_status_text->SetLabel(final_message);
                self->update_ui();
                self->start_post_close(false, final_message);
            });
        } else {
            wxTheApp->CallAfter([weak, err]() {
                ArtisanPrintDialog *self = weak.get();
                if (!self)
                    return;
                self->m_transferring = false;
                self->show_error(err, _L("Upload"));
                self->update_ui();
            });
        }
        boost::system::error_code ec;
        boost::filesystem::remove(temp_path, ec);
    }).detach();
}

void ArtisanPrintDialog::show_error(const Artisan::HttpError &err, const wxString &phase)
{
    m_status_text->SetForegroundColour(wxColour(0xd0, 0x1b, 0x1b));
    m_status_text->SetLabel(wxString::Format(_L("%s failed: %s"), phase, error_text(err)));
    wxMessageBox(error_text(err), _L("Operation failed"), wxOK | wxICON_ERROR, this);
}

wxString ArtisanPrintDialog::error_text(const Artisan::HttpError &err) const
{
    switch (err.code) {
    case Artisan::HttpErrorCode::Auth: return _L("Incorrect API key, or it was reset on the screen. Edit the device key.");
    case Artisan::HttpErrorCode::RemoteOff: return _L("Remote connection is disabled on the screen.");
    case Artisan::HttpErrorCode::EmergencyStop: return _L("The device is in E-stop. Release it first.");
    case Artisan::HttpErrorCode::Busy: return _L("Device busy: upload only. Wait for the job to finish.");
    case Artisan::HttpErrorCode::NotHomed: return _L("The device is not homed; it will home and start automatically. Try again later.");
    case Artisan::HttpErrorCode::LevelingActive: return _L("The device is leveling. Wait for it to finish.");
    case Artisan::HttpErrorCode::InvalidFile: return _L("Invalid or missing file. Export again.");
    case Artisan::HttpErrorCode::InvalidPlate: return _L("The selected plate is missing or not printable.");
    case Artisan::HttpErrorCode::Unsupported3mf: return _L("The screen cannot parse this 3mf. Check the version or use fallback gcode.");
    case Artisan::HttpErrorCode::WrongPrinterModel: return _L("The 3mf printer model does not match the device.");
    case Artisan::HttpErrorCode::ParseFailed: return _L("G-code parsing failed. Slice/export again.");
    case Artisan::HttpErrorCode::MapUnsupported: return _L("Nozzle mapping is unsupported or could not be written.");
    case Artisan::HttpErrorCode::MapBusy: return _L("Device busy; cannot write nozzle mapping.");
    case Artisan::HttpErrorCode::Timeout: return _L("Request timed out. Check the network and retry.");
    case Artisan::HttpErrorCode::Network: return _L("Cannot reach the device. Check IP/port and network.");
    case Artisan::HttpErrorCode::Server: return _L("The screen returned a server error.");
    default: return err.reason.empty() ? _L("Unknown error") : utf8(err.reason);
    }
}

wxString ArtisanPrintDialog::current_plate_name() const
{
    if (m_plate_view_idx < 0 || m_plate_view_idx >= (int)m_plates.size())
        return _L("Current plate");
    return m_plates[m_plate_view_idx].name;
}

wxString ArtisanPrintDialog::build_upload_name(bool all) const
{
    // Use the project/file name as the task prefix. Falling back to the plate
    // name keeps "Untitled" projects identifiable, and avoids the old
    // Artisan_all_ prefix that told the user nothing about the print job.
    wxString project;
    if (m_plater)
        project = m_plater->get_project_name();
    if (project.empty() || project == _L("Untitled"))
        project = current_plate_name();

    std::string base = sanitize_name(short_name(project));
    if (all) {
        base += "_all";
    } else {
        base += "_plate" + std::to_string(selected_plate_1based());
    }
    const wxString stamp = wxDateTime::Now().Format("%H%M%S");
    return utf8(base) + "_" + stamp + ".gcode.3mf";
}

int ArtisanPrintDialog::selected_plate_1based() const
{
    if (m_plate_view_idx < 0 || m_plate_view_idx >= (int)m_plates.size())
        return 0;
    return m_plates[m_plate_view_idx].index;
}

int ArtisanPrintDialog::selected_export_index(bool all) const
{
    return all ? PLATE_ALL_IDX : (selected_plate_1based() - 1);
}

void ArtisanPrintDialog::on_timer(wxTimerEvent &e)
{
    if (m_post_timer && &e.GetTimer() == m_post_timer)
        return;
    refresh_status();
}

void ArtisanPrintDialog::start_post_close(bool navigate, const wxString &message)
{
    if (!m_post_timer)
        return;
    m_post_navigate = navigate;
    m_post_message = message;
    m_post_remaining = 5;
    m_post_closing = true;
    m_status_text->SetLabel(wxString::Format("%s · %ds", m_post_message, m_post_remaining));
    update_ui();
    m_post_timer->Start(1000);
}

void ArtisanPrintDialog::on_post_timer(wxTimerEvent &)
{
    --m_post_remaining;
    if (m_post_remaining <= 0) {
        m_post_timer->Stop();
        m_post_closing = false;
        if (m_post_navigate) {
            wxTheApp->CallAfter([]() {
                if (wxGetApp().mainframe)
                    wxGetApp().mainframe->select_tab(MainFrame::TabPosition::tpMonitor);
            });
        }
        EndModal(wxID_OK);
        return;
    }
    m_status_text->SetLabel(wxString::Format("%s · %ds", m_post_message, m_post_remaining));
}

void ArtisanPrintDialog::on_close(wxCloseEvent &e)
{
    if (m_transferring) {
        if (wxMessageBox(_L("Upload is still running. Close and cancel?"), _L("Cancel upload"), wxYES_NO | wxICON_QUESTION, this) != wxYES) {
            e.Veto();
            return;
        }
        if (m_cancel_flag)
            m_cancel_flag->store(true);
    }
    m_closing = true;
    if (m_timer)
        m_timer->Stop();
    EndModal(wxID_CANCEL);
}

} // namespace GUI
} // namespace Slic3r
