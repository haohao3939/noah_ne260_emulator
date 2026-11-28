#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "display.hpp"
#include "memory.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

static int map_vk_to_ne260_key(WPARAM vk) {
    switch (vk) {
        case VK_UP:        return 1;  // UP
        case VK_DOWN:      return 2;  // DOWN
        case VK_RIGHT:     return 3;  // kbRIGHT
        case VK_LEFT:      return 4;  // kbLEFT
        case VK_OEM_PLUS:
        case VK_ADD:       return 5;  // VOICE UP
        case VK_OEM_MINUS:
        case VK_SUBTRACT:  return 6;  // VOICE DOWN
        case VK_RETURN:
        case VK_SPACE:     return 8;  // kbOK
        case VK_ESCAPE:
        case VK_BACK:      return 15; // kbCLEAR
        default:           return -1;
    }
}

namespace {

constexpr int IDC_BTN_OK     = 101;
constexpr int IDC_BTN_BACK   = 102;
constexpr int IDC_BTN_VOL_UP = 103;
constexpr int IDC_BTN_VOL_DN = 104;
constexpr int IDC_BTN_POWER  = 105;

LRESULT CALLBACK keypad_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* disp = reinterpret_cast<LcdDisplay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_COMMAND && disp && HIWORD(wp) == BN_CLICKED) {
        int id = LOWORD(wp);
        if (id == IDC_BTN_POWER) {
            disp->push_event({InputEvent::Kind::Key, 1, 10, 1}); // long press kbCLEAR = Power
            return 0;
        }
        int32_t key_id = -1;
        if (id == IDC_BTN_OK) key_id = 8;          // kbOK
        else if (id == IDC_BTN_BACK) key_id = 15;  // kbCLEAR
        else if (id == IDC_BTN_VOL_UP) key_id = 5; // VOICE UP
        else if (id == IDC_BTN_VOL_DN) key_id = 6; // VOICE DOWN
        if (key_id >= 0) {
            disp->push_event({InputEvent::Kind::Key, 1, key_id, 0}); // short press
        }
        return 0;
    }
    if (disp && msg == WM_KEYDOWN && !(lp & (1 << 30))) {
        if (wp == VK_F12) {
            disp->push_event({InputEvent::Kind::Key, 1, 10, 1}); // long press kbCLEAR = Power
            return 0;
        }
        int k = map_vk_to_ne260_key(wp);
        if (k >= 0) disp->push_event({InputEvent::Kind::Key, 1, k, 0});
        return 0;
    }
    if (msg == WM_CLOSE) {
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void draw_board_window(HWND hwnd, HDC hdc, LcdDisplay* disp) {
    RECT client{};
    GetClientRect(hwnd, &client);
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;
    if (cw <= 0 || ch <= 0) return;

    HDC memdc = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ old_bmp = SelectObject(memdc, bmp);

    // Background
    HBRUSH bg_brush = CreateSolidBrush(RGB(240, 242, 245));
    FillRect(memdc, &client, bg_brush);
    DeleteObject(bg_brush);

    const int canvas_w = LcdDisplay::BOARD_CANVAS_W;
    const int canvas_h = LcdDisplay::BOARD_CANVAS_H;
    const int split_px = LcdDisplay::BOARD_SPLIT_X / LcdDisplay::BOARD_SCALE; // 345
    const int hinge_l_px = 1602 / LcdDisplay::BOARD_SCALE; // 320
    const int hinge_r_px = 1865 / LcdDisplay::BOARD_SCALE; // 373

    // Left board & Right board paper surface
    RECT left_rc{2, 2, split_px - 1, canvas_h - 2};
    RECT right_rc{split_px + 1, 2, canvas_w - 2, canvas_h - 2};
    HBRUSH board_brush = CreateSolidBrush(RGB(252, 251, 246));
    FillRect(memdc, &left_rc, board_brush);
    FillRect(memdc, &right_rc, board_brush);
    DeleteObject(board_brush);

    // Center hinge gap (X: 1602..1865)
    RECT hinge_rc{hinge_l_px, 2, hinge_r_px, canvas_h - 2};
    HBRUSH hinge_brush = CreateSolidBrush(RGB(224, 227, 232));
    FillRect(memdc, &hinge_rc, hinge_brush);
    DeleteObject(hinge_brush);

    // Subtle 20mm (200 unit = 40 px) grid
    HPEN grid_pen = CreatePen(PS_SOLID, 1, RGB(236, 236, 232));
    HGDIOBJ old_pen = SelectObject(memdc, grid_pen);
    for (int gx = 40; gx < canvas_w; gx += 40) {
        MoveToEx(memdc, gx, 2, nullptr);
        LineTo(memdc, gx, canvas_h - 2);
    }
    for (int gy = 40; gy < canvas_h; gy += 40) {
        MoveToEx(memdc, 2, gy, nullptr);
        LineTo(memdc, canvas_w - 2, gy);
    }
    SelectObject(memdc, old_pen);
    DeleteObject(grid_pen);

    // Panel key zones from ne260_panelkey.bin
    HPEN zone_pen = CreatePen(PS_SOLID, 1, RGB(190, 210, 230));
    HGDIOBJ old_brush = SelectObject(memdc, GetStockObject(NULL_BRUSH));
    old_pen = SelectObject(memdc, zone_pen);
    for (const auto& z : disp->panel_keys()) {
        int x1 = z.x1 / LcdDisplay::BOARD_SCALE;
        int y1 = z.y1 / LcdDisplay::BOARD_SCALE;
        int x2 = z.x2 / LcdDisplay::BOARD_SCALE;
        int y2 = z.y2 / LcdDisplay::BOARD_SCALE;
        Rectangle(memdc, x1, y1, x2, y2);
    }
    SelectObject(memdc, old_pen);
    DeleteObject(zone_pen);

    // Board borders & center split line
    HPEN border_pen = CreatePen(PS_SOLID, 2, RGB(120, 130, 145));
    old_pen = SelectObject(memdc, border_pen);
    Rectangle(memdc, 1, 1, canvas_w - 1, canvas_h - 1);
    MoveToEx(memdc, split_px, 1, nullptr);
    LineTo(memdc, split_px, canvas_h - 1);
    SelectObject(memdc, old_pen);
    SelectObject(memdc, old_brush);
    DeleteObject(border_pen);

    // Labels for Left Board / Right Board
    HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    HGDIOBJ old_font = SelectObject(memdc, font);
    SetBkMode(memdc, TRANSPARENT);
    SetTextColor(memdc, RGB(90, 100, 115));
    RECT lbl_l{10, 6, split_px - 10, 28};
    RECT lbl_r{split_px + 10, 6, canvas_w - 10, 28};
    DrawTextW(memdc, L"左板 (Left: X 0~1726, ~172.6x264.6 mm)", -1, &lbl_l, DT_LEFT | DT_SINGLELINE);
    DrawTextW(memdc, L"右板 (Right: X 1726~3452, ~172.6x264.6 mm)", -1, &lbl_r, DT_LEFT | DT_SINGLELINE);

    // Last click marker
    if (disp->last_board_x() >= 0 && disp->last_board_y() >= 0) {
        int px = disp->last_board_x() / LcdDisplay::BOARD_SCALE;
        int py = disp->last_board_y() / LcdDisplay::BOARD_SCALE;
        HPEN mark_pen = CreatePen(PS_SOLID, 2, RGB(220, 40, 40));
        old_pen = SelectObject(memdc, mark_pen);
        old_brush = SelectObject(memdc, GetStockObject(NULL_BRUSH));
        Ellipse(memdc, px - 6, py - 6, px + 7, py + 7);
        MoveToEx(memdc, px - 10, py, nullptr);
        LineTo(memdc, px + 11, py);
        MoveToEx(memdc, px, py - 10, nullptr);
        LineTo(memdc, px, py + 11);
        SelectObject(memdc, old_pen);
        SelectObject(memdc, old_brush);
        DeleteObject(mark_pen);
    }

    // Bottom status bar
    RECT status_rc{0, canvas_h, cw, ch};
    HBRUSH status_bg = CreateSolidBrush(RGB(230, 233, 238));
    FillRect(memdc, &status_rc, status_bg);
    DeleteObject(status_bg);

    wchar_t status_buf[160]{};
    if (disp->last_board_x() >= 0) {
        const wchar_t* side = (disp->last_board_x() < LcdDisplay::BOARD_SPLIT_X) ? L"左板" : L"右板";
        std::swprintf(status_buf, 160,
                      L" %s | 原始坐标: (%d, %d) | 物理位置: (%.1f mm, %.1f mm)",
                      side, disp->last_board_x(), disp->last_board_y(),
                      disp->last_board_x() / 10.0, disp->last_board_y() / 10.0);
    } else {
        std::swprintf(status_buf, 160,
                      L" 点击左板或右板模拟点读笔触点 (总尺寸: 345.2 x 264.6 mm, 单板: 172.6 x 264.6 mm)");
    }
    SetTextColor(memdc, RGB(35, 40, 48));
    DrawTextW(memdc, status_buf, -1, &status_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(memdc, old_font);

    BitBlt(hdc, 0, 0, cw, ch, memdc, 0, 0, SRCCOPY);
    SelectObject(memdc, old_bmp);
    DeleteObject(bmp);
    DeleteDC(memdc);
}

LRESULT CALLBACK board_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* disp = reinterpret_cast<LcdDisplay*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (disp) {
            draw_board_window(hwnd, hdc, disp);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (disp) {
        int px = static_cast<int>(static_cast<short>(LOWORD(lp)));
        int py = static_cast<int>(static_cast<short>(HIWORD(lp)));
        int32_t bx = std::clamp<int32_t>(px * LcdDisplay::BOARD_SCALE, 0, LcdDisplay::BOARD_MAX_X);
        int32_t by = std::clamp<int32_t>(py * LcdDisplay::BOARD_SCALE, 0, LcdDisplay::BOARD_MAX_Y);

        if (msg == WM_LBUTTONDOWN && py < LcdDisplay::BOARD_CANVAS_H) {
            SetCapture(hwnd);
            disp->set_board_mouse_down(true);
            disp->set_last_board_pos(bx, by);
            disp->push_event({InputEvent::Kind::Board, 1, bx, by});
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (msg == WM_LBUTTONUP && disp->board_mouse_down()) {
            ReleaseCapture();
            disp->set_board_mouse_down(false);
            disp->push_event({InputEvent::Kind::Board, 2, bx, by});
            return 0;
        }
        if (msg == WM_KEYDOWN && !(lp & (1 << 30))) {
            if (wp == VK_F12) {
                disp->push_event({InputEvent::Kind::Key, 1, 10, 1});
                return 0;
            }
            int k = map_vk_to_ne260_key(wp);
            if (k >= 0) disp->push_event({InputEvent::Kind::Key, 1, k, 0});
            return 0;
        }
    }
    if (msg == WM_CLOSE) {
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

static LRESULT CALLBACK lcd_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* disp = reinterpret_cast<LcdDisplay*>(GetWindowLongPtrA(hwnd, GWLP_USERDATA));
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (disp) {
            (void)hdc;
            disp->present();
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (disp) {
        int s = disp->scale();
        int mx = static_cast<int>(static_cast<short>(LOWORD(lp))) / s;
        int my = static_cast<int>(static_cast<short>(HIWORD(lp))) / s;
        if (mx < 0) mx = 0;
        if (mx >= static_cast<int>(LcdDisplay::WIDTH)) mx = LcdDisplay::WIDTH - 1;
        if (my < 0) my = 0;
        if (my >= static_cast<int>(LcdDisplay::HEIGHT)) my = LcdDisplay::HEIGHT - 1;

        if (msg == WM_LBUTTONDOWN) {
            SetCapture(hwnd);
            disp->set_mouse_down(true);
            disp->push_event({InputEvent::Kind::Touch, 1, mx, my}); // 1 = DN
            return 0;
        }
        if (msg == WM_LBUTTONUP) {
            ReleaseCapture();
            disp->set_mouse_down(false);
            disp->push_event({InputEvent::Kind::Touch, 0, mx, my}); // 0 = UP
            return 0;
        }
        if (msg == WM_MOUSEMOVE && disp->mouse_down()) {
            disp->push_event({InputEvent::Kind::Touch, 2, mx, my}); // 2 = MV
            return 0;
        }
        if (msg == WM_KEYDOWN && !(lp & (1 << 30))) {
            if (wp == VK_F12) {
                disp->push_event({InputEvent::Kind::Key, 1, 10, 1});
                return 0;
            }
            int k = map_vk_to_ne260_key(wp);
            if (k >= 0) disp->push_event({InputEvent::Kind::Key, 1, k, 0});
            return 0;
        }
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

bool LcdDisplay::pop_event(InputEvent& out) {
    if (events_.empty()) return false;
    out = events_.front();
    events_.pop_front();
    return true;
}

LcdDisplay::LcdDisplay() : pixels_(WIDTH * HEIGHT, 0u) {}

LcdDisplay::~LcdDisplay() {
    if (key_hwnd_) {
        DestroyWindow(reinterpret_cast<HWND>(key_hwnd_));
        key_hwnd_ = nullptr;
    }
    if (board_hwnd_) {
        DestroyWindow(reinterpret_cast<HWND>(board_hwnd_));
        board_hwnd_ = nullptr;
    }
    if (hwnd_) {
        DestroyWindow(reinterpret_cast<HWND>(hwnd_));
        hwnd_ = nullptr;
    }
}

void LcdDisplay::load_panel_keys() {
    panel_keys_.clear();
    FILE* f = std::fopen("extracted\\B\\ne260_panelkey.bin", "rb");
    if (!f) {
        f = std::fopen("..\\extracted\\B\\ne260_panelkey.bin", "rb");
    }
    if (!f) return;

    uint8_t hdr[64]{};
    if (std::fread(hdr, 1, 64, f) != 64) {
        std::fclose(f);
        return;
    }
    uint32_t count = 0;
    std::memcpy(&count, hdr + 28, 4);
    if (count > 512) count = 512;

    panel_keys_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint16_t rec[5]{};
        if (std::fread(rec, sizeof(uint16_t), 5, f) != 5) break;
        panel_keys_.push_back({rec[0], rec[1], rec[2], rec[3], rec[4]});
    }
    std::fclose(f);
}

bool LcdDisplay::init_keypad_window(int x, int y) {
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = keypad_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"NE260KeypadWindow";
    RegisterClassW(&wc);

    RECT rc{0, 0, 200, 320};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"NE260 \u72EC\u7ACB\u6309\u952E", style,
        x, y, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hinst, nullptr);
    if (!hwnd) return false;

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

    HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    struct BtnSpec { int id; const wchar_t* label; int y; };
    const BtnSpec btns[] = {
        {IDC_BTN_OK,     L"\u786E\u8BA4 (OK)",             20},
        {IDC_BTN_BACK,   L"\u8FD4\u56DE (Back)",           80},
        {IDC_BTN_VOL_UP, L"\u97F3\u91CF +",                140},
        {IDC_BTN_VOL_DN, L"\u97F3\u91CF -",                200},
        {IDC_BTN_POWER,  L"\u7535\u6E90 (\u5F00/\u5173\u673A)", 260},
    };
    for (const auto& b : btns) {
        HWND hbtn = CreateWindowExW(
            0, L"BUTTON", b.label,
            WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
            20, b.y, 160, 44,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(b.id)), hinst, nullptr);
        SendMessageW(hbtn, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    key_hwnd_ = hwnd;
    return true;
}

bool LcdDisplay::init_board_window(int x, int y) {
    load_panel_keys();
    HINSTANCE hinst = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = board_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorA(nullptr, IDC_CROSS);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    wc.lpszClassName = L"NE260BoardWindow";
    RegisterClassW(&wc);

    RECT rc{0, 0, BOARD_CANVAS_W, BOARD_CANVAS_H + BOARD_STATUS_H};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"NE260 \u6A21\u62DF\u70B9\u8BFB\u677F (\u5DE6\u677F + \u53F3\u677F)", style,
        x, y, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hinst, nullptr);
    if (!hwnd) return false;

    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    board_hwnd_ = hwnd;
    return true;
}

bool LcdDisplay::init_window(int scale, const char* title) {
    scale_ = (scale < 1) ? 1 : (scale > 6 ? 6 : scale);
    HINSTANCE hinst = GetModuleHandleA(nullptr);

    WNDCLASSA wc{};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = lcd_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorA(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = "NE260LcdWindow";
    RegisterClassA(&wc);

    RECT rc{0, 0, static_cast<LONG>(WIDTH * scale_), static_cast<LONG>(HEIGHT * scale_)};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&rc, style, FALSE);

    HWND hwnd = CreateWindowExA(
        0, wc.lpszClassName, title, style,
        60, 40,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hinst, nullptr);
    if (!hwnd) {
        return false;
    }
    SetWindowLongPtrA(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    hwnd_ = hwnd;
    closed_ = false;

    RECT main_rc{};
    GetWindowRect(hwnd, &main_rc);
    init_keypad_window(main_rc.right + 12, main_rc.top);
    init_board_window(main_rc.left, main_rc.bottom + 12);
    return true;
}

bool LcdDisplay::pump_events() {
    if (!hwnd_ || closed_) {
        return false;
    }
    MSG msg{};
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            closed_ = true;
            hwnd_ = nullptr;
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return !closed_;
}

void LcdDisplay::present() {
    if (!hwnd_ || closed_) return;
    HWND hwnd = reinterpret_cast<HWND>(hwnd_);
    HDC hdc = GetDC(hwnd);
    if (!hdc) return;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(WIDTH);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(HEIGHT); // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    StretchDIBits(
        hdc,
        0, 0, static_cast<int>(WIDTH * scale_), static_cast<int>(HEIGHT * scale_),
        0, 0, static_cast<int>(WIDTH), static_cast<int>(HEIGHT),
        pixels_.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(hwnd, hdc);
}

void LcdDisplay::update_from_rgb565(MemoryBus& mem, uint32_t fb_va, uint32_t width, uint32_t height, uint32_t pc) {
    if (fb_va == 0) return;

    if (width == WIDTH && height == HEIGHT) {
        fb_base_ = fb_va;
    }
    uint32_t read_va = (fb_base_ != 0) ? fb_base_ : fb_va;

    uint32_t non_black = 0;
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            uint16_t px = mem.read16(read_va + (y * WIDTH + x) * 2u, pc);
            if (px != 0) non_black++;
            uint8_t r = static_cast<uint8_t>(((px >> 11) & 0x1Fu) * 255u / 31u);
            uint8_t g = static_cast<uint8_t>(((px >> 5) & 0x3Fu) * 255u / 63u);
            uint8_t b = static_cast<uint8_t>((px & 0x1Fu) * 255u / 31u);
            pixels_[y * WIDTH + x] = (static_cast<uint32_t>(r) << 16) |
                                     (static_cast<uint32_t>(g) << 8) |
                                     static_cast<uint32_t>(b);
        }
    }

    non_black_pixels_ = non_black;
    frame_count_++;
    present();
}

bool LcdDisplay::save_bmp(const std::string& path) const {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;

    uint32_t row_bytes = WIDTH * 3u;
    uint32_t pixel_bytes = row_bytes * HEIGHT;
    uint32_t file_size = 54u + pixel_bytes;

    uint8_t hdr[54]{};
    hdr[0] = 'B'; hdr[1] = 'M';
    std::memcpy(hdr + 2, &file_size, 4);
    uint32_t off = 54u;
    std::memcpy(hdr + 10, &off, 4);

    uint32_t bi_size = 40u;
    int32_t bi_w = static_cast<int32_t>(WIDTH);
    int32_t bi_h = -static_cast<int32_t>(HEIGHT); // top-down
    uint16_t bi_planes = 1;
    uint16_t bi_bpp = 24;
    std::memcpy(hdr + 14, &bi_size, 4);
    std::memcpy(hdr + 18, &bi_w, 4);
    std::memcpy(hdr + 22, &bi_h, 4);
    std::memcpy(hdr + 26, &bi_planes, 2);
    std::memcpy(hdr + 28, &bi_bpp, 2);
    std::memcpy(hdr + 34, &pixel_bytes, 4);

    std::fwrite(hdr, 1, 54, f);
    std::vector<uint8_t> row(row_bytes);
    for (uint32_t y = 0; y < HEIGHT; ++y) {
        for (uint32_t x = 0; x < WIDTH; ++x) {
            uint32_t c = pixels_[y * WIDTH + x];
            row[x * 3 + 0] = static_cast<uint8_t>(c & 0xFFu);         // B
            row[x * 3 + 1] = static_cast<uint8_t>((c >> 8) & 0xFFu);  // G
            row[x * 3 + 2] = static_cast<uint8_t>((c >> 16) & 0xFFu); // R
        }
        std::fwrite(row.data(), 1, row_bytes, f);
    }
    std::fclose(f);
    return true;
}
