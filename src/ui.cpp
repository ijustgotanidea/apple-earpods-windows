#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "ui.h"
#include "wasapi_capture.h"

#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <cstring>

namespace {

constexpr UINT IDI_EARPODS_ON    = 101;
constexpr UINT IDI_EARPODS_WAIT  = 102;
constexpr UINT WM_TRAY           = WM_APP + 1;
constexpr UINT WM_STATUS_CHANGED = WM_APP + 2;
constexpr UINT TIMER_REFRESH     = 1;

constexpr UINT IDM_SHOW          = 3001;
constexpr UINT IDM_STARTUP       = 3002;
constexpr UINT IDM_RENAME        = 3003;
constexpr UINT IDM_LANG          = 3004;
constexpr UINT IDM_SOUND         = 3005;
constexpr UINT IDM_EXIT          = 3006;

constexpr const char* RUN_SUBKEY = "Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const char* RUN_VALUE  = "AppleEarPodsBridge";

struct UiStrings {
    const char* tipConnected;
    const char* tipWaitCable;
    const char* tipWaitUsb;
    const char* tipStarting;
    const char* pillOnline;
    const char* pillWaiting;
    const char* lblAdapter;
    const char* lblMic;
    const char* stConnected;
    const char* stDisconnected;
    const char* stWaiting;
    const char* stMicActive;
    const char* stMicOptional;
    const char* fmtMeta;
    const char* lblDacGain;
    const char* lblStartup;
    const char* btnSound;
    const char* btnExit;
    const char* btnLangSwitch;
    const char* menuHide;
    const char* menuShow;
    const char* menuRename;
    const char* menuLang;
};

constexpr UiStrings STR_PT = {
    "Apple EarPods Bridge - Conectado (48 kHz)",
    "Apple EarPods Bridge - Aguardando VB-Cable...",
    "Apple EarPods Bridge - Aguardando adaptador Apple...",
    "Apple EarPods Bridge - Iniciando...",
    "Conectado \xC2\xB7 48k",
    "Aguardando",
    "Adaptador Apple",
    "Microfone",
    "Conectado",
    "Desconectado",
    "Aguardando",
    "Hi-Fi Cable",
    "Opcional",
    "Lat\xC3\xAAncia %.0f ms  \xC2\xB7  %llu pacotes  \xC2\xB7  %llu erros",
    "Ganho do DAC",
    "Iniciar com o Windows",
    "Som do Windows",
    "Sair",
    "EN",
    "Ocultar painel",
    "Abrir painel",
    "Renomear para \"Apple EarPods\"",
    "Language: English (EN)",
};

constexpr UiStrings STR_EN = {
    "Apple EarPods Bridge - Connected (48 kHz)",
    "Apple EarPods Bridge - Waiting for VB-Cable...",
    "Apple EarPods Bridge - Waiting for Apple adapter...",
    "Apple EarPods Bridge - Starting...",
    "Connected \xC2\xB7 48k",
    "Waiting",
    "Apple Adapter",
    "Microphone",
    "Connected",
    "Disconnected",
    "Waiting",
    "Hi-Fi Cable",
    "Optional",
    "Latency %.0f ms  \xC2\xB7  %llu packets  \xC2\xB7  %llu errors",
    "DAC Gain",
    "Start with Windows",
    "Windows Sound",
    "Quit",
    "PT",
    "Hide panel",
    "Open panel",
    "Rename devices to \"Apple EarPods\"",
    "Idioma: Portugu\xC3\xAAs (PT)",
};

// Palette (Apple-inspired dark graphite)
constexpr COLORREF COL_BG        = RGB(22, 24, 30);
constexpr COLORREF COL_CARD      = RGB(31, 35, 44);
constexpr COLORREF COL_BORDER    = RGB(48, 54, 68);
constexpr COLORREF COL_TEXT      = RGB(243, 245, 249);
constexpr COLORREF COL_MUTED     = RGB(142, 151, 168);
constexpr COLORREF COL_GREEN     = RGB(48, 209, 88);
constexpr COLORREF COL_GREEN_BG  = RGB(24, 58, 36);
constexpr COLORREF COL_AMBER     = RGB(255, 159, 10);
constexpr COLORREF COL_AMBER_BG  = RGB(64, 46, 18);
constexpr COLORREF COL_BLUE      = RGB(10, 132, 255);
constexpr COLORREF COL_TRACK     = RGB(52, 58, 72);
constexpr COLORREF COL_BTN       = RGB(38, 43, 55);
constexpr COLORREF COL_BTN_HOV   = RGB(50, 57, 72);
constexpr COLORREF COL_EXIT_BG   = RGB(54, 32, 36);
constexpr COLORREF COL_EXIT_HOV  = RGB(74, 40, 46);
constexpr COLORREF COL_EXIT_TXT  = RGB(255, 105, 97);

enum HoverId { HOV_NONE, HOV_SLIDER, HOV_STARTUP, HOV_SOUND, HOV_LANG, HOV_EXIT };

int sc(int px, int dpi) { return MulDiv(px, dpi, 96); }

void apply_dwm_dark_frame(HWND hwnd) {
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    if (!dwm) return;
    using PFN_DwmSet = HRESULT (WINAPI *)(HWND, DWORD, LPCVOID, DWORD);
    auto setAttr = reinterpret_cast<PFN_DwmSet>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
    if (setAttr) {
        BOOL dark = TRUE;
        setAttr(hwnd, 20, &dark, sizeof(dark)); // DWMWA_USE_IMMERSIVE_DARK_MODE
        DWORD round = 2; // DWMWCP_ROUND
        setAttr(hwnd, 33, &round, sizeof(round));
        COLORREF cap = COL_BG;
        setAttr(hwnd, 35, &cap, sizeof(cap)); // DWMWA_CAPTION_COLOR
    }
    FreeLibrary(dwm);
}

void fill_round_rect(HDC dc, RECT r, int rad, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad, rad);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

void draw_circle(HDC dc, int cx, int cy, int r, COLORREF fill) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, fill);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    Ellipse(dc, cx - r, cy - r, cx + r, cy + r);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

void draw_text(HDC dc, HFONT font, COLORREF col, const char* utf8, RECT r, UINT fmt) {
    wchar_t wbuf[256];
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, wbuf, 256);
    if (n <= 0) return;
    HGDIOBJ of = SelectObject(dc, font);
    SetTextColor(dc, col);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, wbuf, n - 1, &r, fmt | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, of);
}

void position_near_tray(HWND hwnd) {
    RECT wr{}, wa{};
    GetWindowRect(hwnd, &wr);
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &wa, 0);
    int w = wr.right - wr.left, h = wr.bottom - wr.top;
    SetWindowPos(hwnd, NULL, wa.right - w - 16, wa.bottom - h - 16, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
}

} // namespace

struct UiHandle {
    BridgeStats* stats = nullptr;
    std::atomic<bool>* stop = nullptr;

    HWND hwnd = NULL;
    int dpi = 96;
    HFONT fTitle = NULL, fSemi = NULL, fBody = NULL, fSmall = NULL;
    HICON iconOn = NULL, iconWait = NULL, iconBig = NULL;
    NOTIFYICONDATAA nid{};
    UINT wmTaskbarCreated = 0;

    // Interactive rects (computed from dpi)
    RECT rcSliderTrack{}, rcSliderHit{}, rcStartupRow{}, rcBtnSound{}, rcBtnLang{}, rcBtnExit{};
    HoverId hover = HOV_NONE;
    bool isEn = false;
    bool draggingSlider = false;
    bool trackingMouse = false;
};

bool startup_is_enabled() {
    HKEY hk = NULL;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, RUN_SUBKEY, 0, KEY_READ, &hk) != ERROR_SUCCESS) return false;
    char buf[MAX_PATH + 32]{};
    DWORD sz = sizeof(buf), typ = 0;
    bool ok = (RegQueryValueExA(hk, RUN_VALUE, NULL, &typ, reinterpret_cast<LPBYTE>(buf), &sz) == ERROR_SUCCESS) &&
              (typ == REG_SZ) && buf[0] != '\0';
    RegCloseKey(hk);
    return ok;
}

bool startup_set_enabled(bool enable) {
    HKEY hk = NULL;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, RUN_SUBKEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &hk, NULL) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = ERROR_SUCCESS;
    if (enable) {
        char exe[MAX_PATH]{};
        GetModuleFileNameA(NULL, exe, MAX_PATH);
        char cmd[MAX_PATH + 32];
        snprintf(cmd, sizeof(cmd), "\"%s\" --minimized", exe);
        rc = RegSetValueExA(hk, RUN_VALUE, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd), static_cast<DWORD>(strlen(cmd) + 1));
    } else {
        rc = RegDeleteValueA(hk, RUN_VALUE);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;
    }
    RegCloseKey(hk);
    return rc == ERROR_SUCCESS;
}

namespace {

const UiStrings& tr(const UiHandle* ui) { return ui->isEn ? STR_EN : STR_PT; }

void layout_rects(UiHandle* ui) {
    int d = ui->dpi;
    ui->rcSliderTrack = { sc(30, d), sc(206, d), sc(310, d), sc(212, d) };
    ui->rcSliderHit   = { sc(22, d), sc(194, d), sc(318, d), sc(224, d) };
    ui->rcStartupRow  = { sc(16, d), sc(236, d), sc(324, d), sc(266, d) };
    ui->rcBtnSound    = { sc(16, d), sc(278, d), sc(184, d), sc(312, d) };
    ui->rcBtnLang     = { sc(192, d), sc(278, d), sc(232, d), sc(312, d) };
    ui->rcBtnExit     = { sc(240, d), sc(278, d), sc(324, d), sc(312, d) };
}

void sync_tray(UiHandle* ui) {
    if (!ui || !ui->hwnd) return;
    const auto& s = tr(ui);
    bool usb = ui->stats->usbConnected.load(std::memory_order_relaxed);
    bool aud = ui->stats->audioReady.load(std::memory_order_relaxed);
    if (usb && aud) {
        ui->nid.hIcon = ui->iconOn ? ui->iconOn : LoadIconA(NULL, IDI_APPLICATION);
        snprintf(ui->nid.szTip, sizeof(ui->nid.szTip), "%s", s.tipConnected);
    } else if (!aud) {
        ui->nid.hIcon = ui->iconWait ? ui->iconWait : LoadIconA(NULL, IDI_APPLICATION);
        snprintf(ui->nid.szTip, sizeof(ui->nid.szTip), "%s", s.tipWaitCable);
    } else {
        ui->nid.hIcon = ui->iconWait ? ui->iconWait : LoadIconA(NULL, IDI_APPLICATION);
        snprintf(ui->nid.szTip, sizeof(ui->nid.szTip), "%s", s.tipWaitUsb);
    }
    Shell_NotifyIconA(NIM_MODIFY, &ui->nid);
}

void set_slider_from_x(UiHandle* ui, int x) {
    int left = ui->rcSliderTrack.left, right = ui->rcSliderTrack.right;
    if (x < left) x = left;
    if (x > right) x = right;
    double frac = static_cast<double>(x - left) / static_cast<double>(right - left);
    int db = static_cast<int>(frac * 40.0 + 0.5) - 40; // -40 .. 0 dB
    ui->stats->hwVolQ8.store(clamp_vol_q8(static_cast<double>(db)), std::memory_order_relaxed);
    ui->stats->volDirty.store(true, std::memory_order_release);
    InvalidateRect(ui->hwnd, NULL, FALSE);
}

HoverId hit_test(UiHandle* ui, POINT pt) {
    if (PtInRect(&ui->rcSliderHit, pt))  return HOV_SLIDER;
    if (PtInRect(&ui->rcStartupRow, pt)) return HOV_STARTUP;
    if (PtInRect(&ui->rcBtnSound, pt))   return HOV_SOUND;
    if (PtInRect(&ui->rcBtnLang, pt))    return HOV_LANG;
    if (PtInRect(&ui->rcBtnExit, pt))    return HOV_EXIT;
    return HOV_NONE;
}

void paint_panel(UiHandle* ui, HDC outDc) {
    RECT cl{};
    GetClientRect(ui->hwnd, &cl);
    int W = cl.right, H = cl.bottom, d = ui->dpi;
    const auto& s = tr(ui);

    HDC dc = CreateCompatibleDC(outDc);
    HBITMAP bmp = CreateCompatibleBitmap(outDc, W, H);
    HGDIOBJ obmp = SelectObject(dc, bmp);

    HBRUSH bgBr = CreateSolidBrush(COL_BG);
    FillRect(dc, &cl, bgBr);
    DeleteObject(bgBr);

    bool usb = ui->stats->usbConnected.load(std::memory_order_relaxed);
    bool aud = ui->stats->audioReady.load(std::memory_order_relaxed);
    bool online = usb && aud;

    // Header: icon + title + live status pill
    if (ui->iconBig) DrawIconEx(dc, sc(16, d), sc(14, d), ui->iconBig, sc(28, d), sc(28, d), 0, NULL, DI_NORMAL);
    draw_text(dc, ui->fTitle, COL_TEXT, "Apple EarPods", { sc(52, d), sc(14, d), sc(196, d), sc(42, d) }, DT_LEFT);

    RECT pill{ sc(200, d), sc(17, d), sc(324, d), sc(39, d) };
    fill_round_rect(dc, pill, sc(20, d), online ? COL_GREEN_BG : COL_AMBER_BG, online ? COL_GREEN : COL_AMBER);
    draw_circle(dc, pill.left + sc(12, d), (pill.top + pill.bottom) / 2, sc(3, d), online ? COL_GREEN : COL_AMBER);
    draw_text(dc, ui->fSmall, online ? COL_GREEN : COL_AMBER,
              online ? s.pillOnline : s.pillWaiting,
              { pill.left + sc(20, d), pill.top, pill.right - sc(6, d), pill.bottom }, DT_LEFT);

    // Card 1: Connection & live stream telemetry
    RECT c1{ sc(16, d), sc(54, d), sc(324, d), sc(158, d) };
    fill_round_rect(dc, c1, sc(12, d), COL_CARD, COL_BORDER);

    draw_circle(dc, sc(32, d), sc(74, d), sc(4, d), usb ? COL_GREEN : COL_AMBER);
    draw_text(dc, ui->fBody, COL_TEXT, s.lblAdapter, { sc(44, d), sc(63, d), sc(190, d), sc(85, d) }, DT_LEFT);
    draw_text(dc, ui->fBody, usb ? COL_GREEN : COL_MUTED, usb ? s.stConnected : s.stDisconnected,
              { sc(190, d), sc(63, d), sc(310, d), sc(85, d) }, DT_RIGHT);

    draw_circle(dc, sc(32, d), sc(98, d), sc(4, d), aud ? COL_GREEN : COL_AMBER);
    draw_text(dc, ui->fBody, COL_TEXT, "VB-Cable", { sc(44, d), sc(87, d), sc(190, d), sc(109, d) }, DT_LEFT);
    draw_text(dc, ui->fBody, aud ? COL_GREEN : COL_MUTED, aud ? "CABLE Output" : s.stWaiting,
              { sc(190, d), sc(87, d), sc(310, d), sc(109, d) }, DT_RIGHT);

    bool mic = ui->stats->micReady.load(std::memory_order_relaxed);
    draw_circle(dc, sc(32, d), sc(122, d), sc(4, d), (usb && mic) ? COL_GREEN : COL_TRACK);
    draw_text(dc, ui->fBody, COL_TEXT, s.lblMic, { sc(44, d), sc(111, d), sc(190, d), sc(133, d) }, DT_LEFT);
    draw_text(dc, ui->fBody, (usb && mic) ? COL_GREEN : COL_MUTED, mic ? s.stMicActive : s.stMicOptional,
              { sc(190, d), sc(111, d), sc(310, d), sc(133, d) }, DT_RIGHT);

    char meta[128];
    snprintf(meta, sizeof(meta), s.fmtMeta,
             ui->stats->ringFill.load(std::memory_order_relaxed) / 48.0,
             static_cast<unsigned long long>(ui->stats->outPkts.load(std::memory_order_relaxed)),
             static_cast<unsigned long long>(ui->stats->outErrs.load(std::memory_order_relaxed)));
    draw_text(dc, ui->fSmall, COL_MUTED, meta, { sc(30, d), sc(134, d), sc(310, d), sc(152, d) }, DT_LEFT);

    // Card 2: DAC Gain slider
    RECT c2{ sc(16, d), sc(168, d), sc(324, d), sc(228, d) };
    fill_round_rect(dc, c2, sc(12, d), COL_CARD, COL_BORDER);

    int db = static_cast<int>(ui->stats->hwVolQ8.load(std::memory_order_relaxed) / 256);
    if (db < -40) db = -40;
    char dbTxt[32];
    snprintf(dbTxt, sizeof(dbTxt), "%d dB", db);
    draw_text(dc, ui->fSemi, COL_TEXT, s.lblDacGain, { sc(30, d), sc(176, d), sc(200, d), sc(196, d) }, DT_LEFT);
    draw_text(dc, ui->fSemi, COL_BLUE, dbTxt,        { sc(200, d), sc(176, d), sc(310, d), sc(196, d) }, DT_RIGHT);

    fill_round_rect(dc, ui->rcSliderTrack, sc(6, d), COL_TRACK, COL_TRACK);
    double frac = static_cast<double>(db + 40) / 40.0;
    int thumbX = ui->rcSliderTrack.left + static_cast<int>(frac * (ui->rcSliderTrack.right - ui->rcSliderTrack.left) + 0.5);
    RECT filled = ui->rcSliderTrack;
    filled.right = thumbX;
    if (filled.right > filled.left + sc(2, d)) fill_round_rect(dc, filled, sc(6, d), COL_BLUE, COL_BLUE);
    int tr = (ui->hover == HOV_SLIDER || ui->draggingSlider) ? sc(8, d) : sc(7, d);
    draw_circle(dc, thumbX, (ui->rcSliderTrack.top + ui->rcSliderTrack.bottom) / 2, tr, COL_TEXT);

    // Row 3: Startup toggle switch
    bool startOn = startup_is_enabled();
    fill_round_rect(dc, ui->rcStartupRow, sc(10, d),
                    ui->hover == HOV_STARTUP ? COL_BTN : COL_BG,
                    ui->hover == HOV_STARTUP ? COL_BORDER : COL_BG);
    draw_text(dc, ui->fBody, COL_TEXT, s.lblStartup,
              { ui->rcStartupRow.left + sc(10, d), ui->rcStartupRow.top, ui->rcStartupRow.right - sc(56, d), ui->rcStartupRow.bottom }, DT_LEFT);

    RECT sw{ ui->rcStartupRow.right - sc(46, d), ui->rcStartupRow.top + sc(5, d),
             ui->rcStartupRow.right - sc(10, d), ui->rcStartupRow.bottom - sc(5, d) };
    fill_round_rect(dc, sw, sc(20, d), startOn ? COL_GREEN : COL_TRACK, startOn ? COL_GREEN : COL_BORDER);
    int kr = (sw.bottom - sw.top) / 2 - sc(2, d);
    int kx = startOn ? (sw.right - kr - sc(3, d)) : (sw.left + kr + sc(3, d));
    draw_circle(dc, kx, (sw.top + sw.bottom) / 2, kr, COL_TEXT);

    // Bottom buttons: Windows Sound | EN/PT | Exit
    fill_round_rect(dc, ui->rcBtnSound, sc(10, d),
                    ui->hover == HOV_SOUND ? COL_BTN_HOV : COL_BTN, COL_BORDER);
    draw_text(dc, ui->fSemi, COL_TEXT, s.btnSound, ui->rcBtnSound, DT_CENTER);

    fill_round_rect(dc, ui->rcBtnLang, sc(10, d),
                    ui->hover == HOV_LANG ? COL_BTN_HOV : COL_BTN, COL_BORDER);
    draw_text(dc, ui->fSemi, COL_MUTED, s.btnLangSwitch, ui->rcBtnLang, DT_CENTER);

    fill_round_rect(dc, ui->rcBtnExit, sc(10, d),
                    ui->hover == HOV_EXIT ? COL_EXIT_HOV : COL_EXIT_BG, RGB(88, 46, 52));
    draw_text(dc, ui->fSemi, COL_EXIT_TXT, s.btnExit, ui->rcBtnExit, DT_CENTER);

    BitBlt(outDc, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, obmp);
    DeleteObject(bmp);
    DeleteDC(dc);
}

void show_window(UiHandle* ui) {
    position_near_tray(ui->hwnd);
    ShowWindow(ui->hwnd, SW_SHOW);
    SetForegroundWindow(ui->hwnd);
    InvalidateRect(ui->hwnd, NULL, FALSE);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* ui = reinterpret_cast<UiHandle*>(GetWindowLongPtrA(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTA*>(lp);
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return DefWindowProcA(hwnd, msg, wp, lp);
    }
    if (!ui) return DefWindowProcA(hwnd, msg, wp, lp);

    if (ui->wmTaskbarCreated && msg == ui->wmTaskbarCreated) {
        Shell_NotifyIconA(NIM_ADD, &ui->nid);
        sync_tray(ui);
        return 0;
    }
    if (msg == WM_STATUS_CHANGED || (msg == WM_TIMER && wp == TIMER_REFRESH)) {
        sync_tray(ui);
        if (IsWindowVisible(hwnd)) InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        paint_panel(ui, dc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;

    if (msg == WM_MOUSEMOVE) {
        POINT pt{ static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) };
        if (!ui->trackingMouse) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            ui->trackingMouse = true;
        }
        if (ui->draggingSlider) {
            set_slider_from_x(ui, pt.x);
            return 0;
        }
        HoverId h = hit_test(ui, pt);
        if (h != ui->hover) {
            ui->hover = h;
            SetCursor(LoadCursorA(NULL, h == HOV_NONE ? IDC_ARROW : IDC_HAND));
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    if (msg == WM_MOUSELEAVE) {
        ui->trackingMouse = false;
        if (ui->hover != HOV_NONE) {
            ui->hover = HOV_NONE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    if (msg == WM_SETCURSOR && LOWORD(lp) == HTCLIENT) {
        SetCursor(LoadCursorA(NULL, ui->hover == HOV_NONE ? IDC_ARROW : IDC_HAND));
        return TRUE;
    }
    if (msg == WM_LBUTTONDOWN) {
        POINT pt{ static_cast<short>(LOWORD(lp)), static_cast<short>(HIWORD(lp)) };
        HoverId h = hit_test(ui, pt);
        if (h == HOV_SLIDER) {
            ui->draggingSlider = true;
            SetCapture(hwnd);
            set_slider_from_x(ui, pt.x);
        } else if (h == HOV_STARTUP) {
            startup_set_enabled(!startup_is_enabled());
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (h == HOV_SOUND) {
            ShellExecuteA(NULL, "open", "ms-settings:sound", NULL, NULL, SW_SHOWNORMAL);
        } else if (h == HOV_LANG) {
            ui->isEn = !ui->isEn;
            sync_tray(ui);
            InvalidateRect(hwnd, NULL, FALSE);
        } else if (h == HOV_EXIT) {
            ui->stop->store(true);
            DestroyWindow(hwnd);
        }
        return 0;
    }
    if (msg == WM_LBUTTONUP && ui->draggingSlider) {
        ui->draggingSlider = false;
        ReleaseCapture();
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    if (msg == WM_TRAY) {
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
            if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
            else show_window(ui);
            return 0;
        }
        if (lp == WM_RBUTTONUP) {
            const auto& s = tr(ui);
            auto addUtf8 = [](HMENU m, UINT fl, UINT id, const char* u8) {
                wchar_t w[128];
                MultiByteToWideChar(CP_UTF8, 0, u8, -1, w, 128);
                AppendMenuW(m, fl, id, w);
            };
            HMENU menu = CreatePopupMenu();
            addUtf8(menu, MF_STRING, IDM_SHOW, IsWindowVisible(hwnd) ? s.menuHide : s.menuShow);
            addUtf8(menu, MF_STRING | (startup_is_enabled() ? MF_CHECKED : 0), IDM_STARTUP, s.lblStartup);
            addUtf8(menu, MF_STRING, IDM_RENAME, s.menuRename);
            addUtf8(menu, MF_STRING, IDM_LANG, s.menuLang);
            addUtf8(menu, MF_STRING, IDM_SOUND, s.btnSound);
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            addUtf8(menu, MF_STRING, IDM_EXIT, s.btnExit);
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
            DestroyMenu(menu);
            return 0;
        }
    }
    if (msg == WM_COMMAND) {
        switch (LOWORD(wp)) {
            case IDM_SHOW:
                if (IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_HIDE);
                else show_window(ui);
                return 0;
            case IDM_STARTUP:
                startup_set_enabled(!startup_is_enabled());
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            case IDM_RENAME: {
                // Try in-process first; elevate via UAC only if AudioEndpointBuilder requires admin.
                if (wasapi_rename_devices(false, nullptr) == 5) {
                    char exe[MAX_PATH]{};
                    GetModuleFileNameA(NULL, exe, MAX_PATH);
                    ShellExecuteA(hwnd, "runas", exe, "--rename-devices", NULL, SW_HIDE);
                }
                return 0;
            }
            case IDM_LANG:
                ui->isEn = !ui->isEn;
                sync_tray(ui);
                InvalidateRect(hwnd, NULL, FALSE);
                return 0;
            case IDM_SOUND:
                ShellExecuteA(NULL, "open", "ms-settings:sound", NULL, NULL, SW_SHOWNORMAL);
                return 0;
            case IDM_EXIT:
                ui->stop->store(true);
                DestroyWindow(hwnd);
                return 0;
        }
    }
    if (msg == WM_CLOSE || (msg == WM_SYSCOMMAND && (wp & 0xFFF0) == SC_MINIMIZE)) {
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    if (msg == WM_DESTROY) {
        KillTimer(hwnd, TIMER_REFRESH);
        ui->stop->store(true);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

} // namespace

UiHandle* ui_create(BridgeStats* stats, std::atomic<bool>* stop, bool startHidden) {
    SetProcessDPIAware();

    auto* ui = new UiHandle();
    ui->stats = stats;
    ui->stop = stop;
    ui->isEn = (PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_PORTUGUESE);
    ui->wmTaskbarCreated = RegisterWindowMessageA("TaskbarCreated");

    HINSTANCE hInst = GetModuleHandleA(NULL);
    ui->iconBig  = LoadIconA(hInst, MAKEINTRESOURCEA(IDI_EARPODS_ON));
    int cx = GetSystemMetrics(SM_CXSMICON), cy = GetSystemMetrics(SM_CYSMICON);
    ui->iconOn   = reinterpret_cast<HICON>(LoadImageA(hInst, MAKEINTRESOURCEA(IDI_EARPODS_ON),   IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));
    ui->iconWait = reinterpret_cast<HICON>(LoadImageA(hInst, MAKEINTRESOURCEA(IDI_EARPODS_WAIT), IMAGE_ICON, cx, cy, LR_DEFAULTCOLOR));

    WNDCLASSA wc{};
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = hInst;
    wc.hIcon         = ui->iconBig ? ui->iconBig : LoadIconA(NULL, IDI_APPLICATION);
    wc.hCursor       = LoadCursorA(NULL, IDC_ARROW);
    wc.lpszClassName = "AppleEarPodsBridgeWnd";
    RegisterClassA(&wc);

    HDC hdc = GetDC(NULL);
    ui->dpi = hdc ? GetDeviceCaps(hdc, LOGPIXELSX) : 96;
    if (hdc) ReleaseDC(NULL, hdc);

    int d = ui->dpi;
    ui->fTitle = CreateFontA(-sc(17, d), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    ui->fSemi  = CreateFontA(-sc(13, d), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    ui->fBody  = CreateFontA(-sc(13, d), 0, 0, 0, FW_NORMAL,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    ui->fSmall = CreateFontA(-sc(11, d), 0, 0, 0, FW_NORMAL,   FALSE, FALSE, FALSE, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    layout_rects(ui);

    RECT rc{ 0, 0, sc(340, d), sc(328, d) };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    ui->hwnd = CreateWindowExA(0, wc.lpszClassName, "Apple EarPods Bridge", style,
                               CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
                               NULL, NULL, hInst, ui);
    apply_dwm_dark_frame(ui->hwnd);

    ui->nid.cbSize = sizeof(ui->nid);
    ui->nid.hWnd   = ui->hwnd;
    ui->nid.uID    = 1;
    ui->nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    ui->nid.uCallbackMessage = WM_TRAY;
    ui->nid.hIcon  = ui->iconWait ? ui->iconWait : LoadIconA(NULL, IDI_APPLICATION);
    snprintf(ui->nid.szTip, sizeof(ui->nid.szTip), "%s", tr(ui).tipStarting);
    Shell_NotifyIconA(NIM_ADD, &ui->nid);

    SetTimer(ui->hwnd, TIMER_REFRESH, 500, NULL);
    if (!startHidden) show_window(ui);
    return ui;
}

void ui_notify_status(void* uiHandle) {
    auto* ui = static_cast<UiHandle*>(uiHandle);
    if (ui && ui->hwnd) PostMessageA(ui->hwnd, WM_STATUS_CHANGED, 0, 0);
}

void ui_run_loop(UiHandle* ui) {
    if (!ui) return;
    MSG msg;
    while (GetMessageA(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

void ui_destroy(UiHandle* ui) {
    if (!ui) return;
    Shell_NotifyIconA(NIM_DELETE, &ui->nid);
    if (ui->fTitle)   DeleteObject(ui->fTitle);
    if (ui->fSemi)    DeleteObject(ui->fSemi);
    if (ui->fBody)    DeleteObject(ui->fBody);
    if (ui->fSmall)   DeleteObject(ui->fSmall);
    if (ui->iconOn)   DestroyIcon(ui->iconOn);
    if (ui->iconWait) DestroyIcon(ui->iconWait);
    delete ui;
}
