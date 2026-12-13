#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "display.hpp"
#include "memory.hpp"

#include <algorithm>
#include <cmath>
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

struct ZoneVisual {
    const wchar_t* label;
    const wchar_t* short_name;
    COLORREF fill;
    COLORREF border;
    COLORREF text;
    COLORREF accent;
    int group; // 0=other, 1=tab, 2=card, 3=pet, 4=dict, 5=kbd, 6=bottom
};

ZoneVisual get_zone_visual(uint16_t key_id) {
    switch (key_id) {
        // Left category tabs (6)
        case 208: return {L"英\n语\n学\n习", L"英语学习", RGB(240, 128, 160), RGB(205, 85, 120), RGB(255, 255, 255), RGB(255, 215, 225), 1};
        case 209: return {L"语\n文\n学\n习", L"语文学习", RGB(105, 195, 115), RGB(65, 155, 75), RGB(255, 255, 255), RGB(215, 245, 215), 1};
        case 210: return {L"数\n学\n学\n习", L"数学学习", RGB(245, 158, 66), RGB(205, 118, 35), RGB(255, 255, 255), RGB(255, 232, 200), 1};
        case 212: return {L"课\n外\n辅\n导", L"课外辅导", RGB(125, 145, 230), RGB(85, 105, 195), RGB(255, 255, 255), RGB(220, 228, 255), 1};
        case 211: return {L"疯\n狂\n宝\n贝", L"疯狂宝贝", RGB(66, 185, 205), RGB(40, 145, 165), RGB(255, 255, 255), RGB(205, 245, 250), 1};
        case 213: return {L"动\n漫\n故\n事", L"动漫故事", RGB(210, 110, 200), RGB(170, 75, 160), RGB(255, 255, 255), RGB(248, 218, 245), 1};

        // Left feature cards: Row 1 (English)
        case 216: return {L"英语课堂", L"英语课堂", RGB(255, 250, 252), RGB(230, 160, 185), RGB(70, 45, 60), RGB(240, 128, 160), 2};
        case 217: return {L"音标学习", L"音标学习", RGB(255, 250, 252), RGB(230, 160, 185), RGB(70, 45, 60), RGB(240, 128, 160), 2};
        case 218: return {L"字母学习", L"字母学习", RGB(255, 250, 252), RGB(230, 160, 185), RGB(70, 45, 60), RGB(240, 128, 160), 2};
        case 219: return {L"英语会话", L"英语会话", RGB(255, 250, 252), RGB(230, 160, 185), RGB(70, 45, 60), RGB(240, 128, 160), 2};
        // Row 2 (Chinese)
        case 220: return {L"语文课堂", L"语文课堂", RGB(248, 255, 249), RGB(145, 205, 155), RGB(40, 75, 45), RGB(105, 195, 115), 2};
        case 221: return {L"诗词乐园", L"诗词乐园", RGB(248, 255, 249), RGB(145, 205, 155), RGB(40, 75, 45), RGB(105, 195, 115), 2};
        case 222: return {L"轻松作文", L"轻松作文", RGB(248, 255, 249), RGB(145, 205, 155), RGB(40, 75, 45), RGB(105, 195, 115), 2};
        case 223: return {L"汉字学习", L"汉字学习", RGB(248, 255, 249), RGB(145, 205, 155), RGB(40, 75, 45), RGB(105, 195, 115), 2};
        // Row 3 (Math)
        case 224: return {L"数学课堂", L"数学课堂", RGB(255, 252, 246), RGB(235, 180, 115), RGB(85, 55, 25), RGB(245, 158, 66), 2};
        case 225: return {L"奥数天地", L"奥数天地", RGB(255, 252, 246), RGB(235, 180, 115), RGB(85, 55, 25), RGB(245, 158, 66), 2};
        case 226: return {L"数学乐园", L"数学乐园", RGB(255, 252, 246), RGB(235, 180, 115), RGB(85, 55, 25), RGB(245, 158, 66), 2};
        case 227: return {L"数学故事", L"数学故事", RGB(255, 252, 246), RGB(235, 180, 115), RGB(85, 55, 25), RGB(245, 158, 66), 2};
        // Row 4 (Extra tutoring)
        case 232: return {L"多科辅导", L"多科辅导", RGB(248, 250, 255), RGB(155, 175, 230), RGB(40, 52, 95), RGB(125, 145, 230), 2};
        case 233: return {L"百科搜学", L"百科搜学", RGB(248, 250, 255), RGB(155, 175, 230), RGB(40, 52, 95), RGB(125, 145, 230), 2};
        case 234: return {L"动漫国学", L"动漫国学", RGB(248, 250, 255), RGB(155, 175, 230), RGB(40, 52, 95), RGB(125, 145, 230), 2};
        case 235: return {L"眼保健操", L"眼保健操", RGB(248, 250, 255), RGB(155, 175, 230), RGB(40, 52, 95), RGB(125, 145, 230), 2};
        // Row 5 (Crazy Baby)
        case 228: return {L"疯狂视频", L"疯狂视频", RGB(246, 253, 255), RGB(120, 200, 215), RGB(30, 75, 85), RGB(66, 185, 205), 2};
        case 229: return {L"疯狂儿歌", L"疯狂儿歌", RGB(246, 253, 255), RGB(120, 200, 215), RGB(30, 75, 85), RGB(66, 185, 205), 2};
        case 230: return {L"疯狂小诗", L"疯狂小诗", RGB(246, 253, 255), RGB(120, 200, 215), RGB(30, 75, 85), RGB(66, 185, 205), 2};
        case 231: return {L"疯狂会话", L"疯狂会话", RGB(246, 253, 255), RGB(120, 200, 215), RGB(30, 75, 85), RGB(66, 185, 205), 2};
        // Row 6 (Anime Stories)
        case 236: return {L"成语故事", L"成语故事", RGB(254, 248, 255), RGB(210, 150, 205), RGB(80, 40, 78), RGB(210, 110, 200), 2};
        case 237: return {L"童话故事", L"童话故事", RGB(254, 248, 255), RGB(210, 150, 205), RGB(80, 40, 78), RGB(210, 110, 200), 2};
        case 238: return {L"寓言故事", L"寓言故事", RGB(254, 248, 255), RGB(210, 150, 205), RGB(80, 40, 78), RGB(210, 110, 200), 2};
        case 239: return {L"科普故事", L"科普故事", RGB(254, 248, 255), RGB(210, 150, 205), RGB(80, 40, 78), RGB(210, 110, 200), 2};

        // Right Pet Park (7 buildings)
        case 243: return {L"宠物商店", L"宠物商店", RGB(255, 232, 198), RGB(220, 140, 60), RGB(130, 60, 15), RGB(245, 165, 70), 3};
        case 241: return {L"宠物背单词", L"宠物背单词", RGB(255, 244, 190), RGB(215, 165, 45), RGB(115, 75, 10), RGB(240, 190, 60), 3};
        case 250: return {L"技能学校", L"技能学校", RGB(212, 235, 255), RGB(80, 145, 215), RGB(25, 65, 120), RGB(95, 165, 230), 3};
        case 244: return {L"宠物家居", L"宠物家居", RGB(225, 242, 255), RGB(95, 155, 210), RGB(30, 70, 115), RGB(115, 175, 225), 3};
        case 251: return {L"智力大挑战", L"智力大挑战", RGB(255, 222, 210), RGB(215, 105, 80), RGB(125, 40, 25), RGB(235, 125, 95), 3};
        case 242: return {L"我的家", L"我的家", RGB(255, 236, 218), RGB(215, 125, 85), RGB(120, 50, 25), RGB(235, 145, 105), 3};
        case 240: return {L"我的资料", L"我的资料", RGB(236, 226, 255), RGB(140, 105, 210), RGB(65, 40, 120), RGB(160, 125, 225), 3};

        // Right Dictionaries (5 books)
        case 245: return {L"新课标\n英汉\n词典", L"新课标英汉词典", RGB(245, 246, 248), RGB(175, 180, 190), RGB(45, 50, 60), RGB(215, 65, 65), 4};
        case 246: return {L"小学生\n多功能\n字典", L"小学生多功能字典", RGB(218, 72, 72), RGB(170, 42, 42), RGB(255, 248, 220), RGB(245, 200, 75), 4};
        case 247: return {L"动漫\n词典", L"动漫词典", RGB(245, 252, 240), RGB(105, 180, 95), RGB(35, 95, 40), RGB(115, 195, 85), 4};
        case 248: return {L"新世纪\n汉英\n词典", L"新世纪汉英词典", RGB(58, 92, 178), RGB(38, 62, 135), RGB(255, 255, 255), RGB(220, 75, 75), 4};
        case 249: return {L"中国成语\n大辞典", L"中国成语大辞典", RGB(168, 124, 82), RGB(120, 82, 48), RGB(255, 246, 215), RGB(215, 175, 110), 4};

        // Keyboard special keys
        case 46:  return {L".", L"小数点 .", RGB(250, 252, 232), RGB(175, 180, 145), RGB(50, 55, 45), 0, 5};
        case 45:  return {L"-", L"减号 -", RGB(250, 252, 232), RGB(175, 180, 145), RGB(50, 55, 45), 0, 5};
        case 14:  return {L"清空", L"清空", RGB(245, 242, 228), RGB(175, 170, 145), RGB(60, 55, 45), 0, 5};
        case 1:   return {L"↑", L"上 ↑", RGB(210, 232, 252), RGB(120, 165, 215), RGB(30, 65, 115), 0, 5};
        case 2:   return {L"↓", L"下 ↓", RGB(210, 232, 252), RGB(120, 165, 215), RGB(30, 65, 115), 0, 5};
        case 3:   return {L"→", L"右 →", RGB(210, 232, 252), RGB(120, 165, 215), RGB(30, 65, 115), 0, 5};
        case 4:   return {L"←", L"左 ←", RGB(210, 232, 252), RGB(120, 165, 215), RGB(30, 65, 115), 0, 5};
        case 21:  return {L"删除", L"删除", RGB(245, 242, 228), RGB(175, 170, 145), RGB(60, 55, 45), 0, 5};
        case 8:   return {L"确定", L"确定", RGB(245, 175, 185), RGB(195, 105, 120), RGB(115, 30, 45), 0, 5};
        case 15:  return {L"返回", L"返回", RGB(245, 175, 185), RGB(195, 105, 120), RGB(115, 30, 45), 0, 5};
        case 25:  return {L"发音", L"发音", RGB(236, 234, 242), RGB(165, 162, 180), RGB(55, 52, 70), 0, 5};
        case 128: return {L"拼音", L"拼音", RGB(236, 234, 242), RGB(165, 162, 180), RGB(55, 52, 70), 0, 5};
        case 129: return {L"部首", L"部首", RGB(236, 234, 242), RGB(165, 162, 180), RGB(55, 52, 70), 0, 5};
        case 32:  return {L"空格", L"空格", RGB(236, 234, 242), RGB(165, 162, 180), RGB(55, 52, 70), 0, 5};

        // Bottom bar left & right
        case 17:  return {L"上一页", L"上一页", RGB(218, 236, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 18:  return {L"下一页", L"下一页", RGB(218, 236, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 23:  return {L"点读", L"点读", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 24:  return {L"辅导", L"辅导", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 27:  return {L"听课文", L"听课文", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 28:  return {L"领读", L"领读", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 29:  return {L"复读", L"复读", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 30:  return {L"跟读", L"跟读", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 26:  return {L"背单词", L"背单词", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 31:  return {L"测试", L"测试", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 134: return {L"变速", L"变速", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};
        case 159: return {L"翻译", L"翻译", RGB(222, 240, 255), RGB(105, 155, 215), RGB(25, 65, 120), 0, 6};

        default:  return {nullptr, nullptr, RGB(245, 248, 252), RGB(170, 185, 205), RGB(45, 55, 70), 0, 0};
    }
}

void format_zone_label(const PanelKeyZone& z, wchar_t* out, size_t cap, bool single_line) {
    ZoneVisual v = get_zone_visual(z.key_id);
    const wchar_t* src = single_line ? v.short_name : v.label;
    if (src) {
        std::wcsncpy(out, src, cap - 1);
        out[cap - 1] = L'\0';
        return;
    }
    if (z.key_id >= '0' && z.key_id <= '9') {
        std::swprintf(out, cap, L"%c", static_cast<wchar_t>(z.key_id));
        return;
    }
    if (z.key_id >= 'a' && z.key_id <= 'z') {
        std::swprintf(out, cap, L"%c", static_cast<wchar_t>(z.key_id - 'a' + 'A'));
        return;
    }
    std::swprintf(out, cap, L"#%u", static_cast<unsigned>(z.key_id));
}

bool lookup_panel_zone_name(const LcdDisplay* disp, int32_t bx, int32_t by, wchar_t* out, size_t cap) {
    for (const auto& z : disp->panel_keys()) {
        if (bx >= z.x1 && bx <= z.x2 && by >= z.y1 && by <= z.y2) {
            wchar_t lbl[64]{};
            format_zone_label(z, lbl, 64, true);
            std::swprintf(out, cap, L"%s (key=%u)", lbl, static_cast<unsigned>(z.key_id));
            return true;
        }
    }
    return false;
}

HFONT create_ui_font(int height, bool bold) {
    return CreateFontW(
        height, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_SWISS, L"Microsoft YaHei UI");
}

void draw_round_box(HDC hdc, RECT rc, int rx, int ry, COLORREF fill, COLORREF border, int border_w = 1) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, border_w, border);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, pen);
    RoundRect(hdc, rc.left, rc.top, rc.right, rc.bottom, rx, ry);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

struct BoardLayout {
    BoardMetrics m{};
    double scale = 0.25;
    int origin_x = 0;
    int origin_y = 0;
    int active_w = 0;
    int header_h = 28;
    int bbar_top = 0;
    int bbar_h = 28;
    int bbar_bottom = 0;
    int status_top = 0;

    int bx_to_px(int32_t bx) const {
        return origin_x + static_cast<int>(std::lround((bx - m.min_x) * scale));
    }
    int by_to_py(int32_t by) const {
        return origin_y + static_cast<int>(std::lround((by - m.min_y) * scale));
    }
    int32_t px_to_bx(int px) const {
        int32_t raw = m.min_x + static_cast<int32_t>(std::lround((px - origin_x) / scale));
        return std::clamp<int32_t>(raw, m.min_x, m.max_x);
    }
    int32_t py_to_by(int py) const {
        if (py >= bbar_top) {
            return (m.bottom_min_y + m.bottom_max_y) / 2;
        }
        int32_t raw = m.min_y + static_cast<int32_t>(std::lround((py - origin_y) / scale));
        return std::clamp<int32_t>(raw, m.min_y, std::max<int32_t>(m.min_y, m.bottom_min_y - 1));
    }
};

BoardLayout compute_board_layout(int cw, int ch, const BoardMetrics& m) {
    BoardLayout L{};
    L.m = m;
    const int status_h = LcdDisplay::BOARD_STATUS_H;
    const int avail_w = std::max(200, cw);
    const int avail_h = std::max(200, ch - status_h);
    const int pad_x = 10;
    const int pad_bottom = 6;
    L.header_h = 22;
    L.status_top = std::max(0, ch - status_h);

    const double span_x = std::max<double>(1.0, static_cast<double>(m.max_x - m.min_x));
    const double main_span_y = std::max<double>(1.0, static_cast<double>(m.bottom_min_y - m.min_y));
    const double bbar_virtual_units = 120.0;

    const double scale_w = std::max(50, avail_w - 2 * pad_x) / span_x;
    const double scale_h = std::max(50, avail_h - L.header_h - pad_bottom) / (main_span_y + bbar_virtual_units);
    L.scale = std::max(0.10, std::min(scale_w, scale_h));

    L.active_w = static_cast<int>(std::lround(span_x * L.scale));
    L.bbar_h = std::max(24, static_cast<int>(std::lround(bbar_virtual_units * L.scale)));
    const int main_h = static_cast<int>(std::lround(main_span_y * L.scale));
    const int total_board_h = L.header_h + main_h + L.bbar_h + pad_bottom;

    L.origin_x = std::max(pad_x, (avail_w - L.active_w) / 2);
    const int top_offset = std::max(0, (avail_h - total_board_h) / 2);
    L.origin_y = top_offset + L.header_h;
    L.bbar_top = L.origin_y + main_h;
    L.bbar_bottom = L.bbar_top + L.bbar_h;
    return L;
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
    SetBkMode(memdc, TRANSPARENT);

    // Outer frame background
    HBRUSH bg_brush = CreateSolidBrush(RGB(232, 236, 242));
    FillRect(memdc, &client, bg_brush);
    DeleteObject(bg_brush);

    const BoardMetrics& m = disp->board_metrics();
    const BoardLayout L = compute_board_layout(cw, ch, m);
    const double s = L.scale;

    // Proportionally scaled ClearType fonts
    auto scaled_font = [&](double units, int min_px, int max_px, bool bold) -> HFONT {
        int px = std::clamp<int>(static_cast<int>(std::lround(units * s)), min_px, max_px);
        return create_ui_font(px, bold);
    };
    HFONT f_header  = scaled_font(62.0, 13, 22, true);
    HFONT f_section = scaled_font(52.0, 12, 18, true);
    HFONT f_card    = scaled_font(48.0, 11, 17, true);
    HFONT f_tab     = scaled_font(46.0, 10, 16, true);
    HFONT f_pet     = scaled_font(44.0, 10, 15, true);
    HFONT f_kbd     = scaled_font(46.0, 10, 16, true);
    HFONT f_small   = scaled_font(40.0, 9,  14, false);
    HFONT f_bbar    = scaled_font(45.0, 9,  13, false);
    HFONT f_dict    = scaled_font(48.0, 9,  13, false);
    HFONT f_status  = create_ui_font(12, false);
    HGDIOBJ old_font = SelectObject(memdc, f_header);

    const int left_x1  = L.bx_to_px(m.left_min_x);
    const int left_x2  = L.bx_to_px(m.left_max_x);
    const int right_x1 = L.bx_to_px(m.right_min_x);
    const int right_x2 = L.bx_to_px(m.right_max_x);
    const int split_px = L.bx_to_px(m.split_x);
    const int panel_top = std::max(2, L.origin_y - L.header_h + 2);
    const int panel_bot = L.bbar_bottom + 5;

    // Left & Right sky-blue board panels driven by m bounds
    draw_round_box(memdc, {left_x1 - 6, panel_top, left_x2 + 6, panel_bot}, 10, 10, RGB(172, 214, 246), RGB(120, 165, 205), 1);
    draw_round_box(memdc, {right_x1 - 6, panel_top, right_x2 + 6, panel_bot}, 10, 10, RGB(172, 214, 246), RGB(120, 165, 205), 1);

    // Center spine / hinge between left & right panels
    const int hinge_l = left_x2 + 6;
    const int hinge_r = right_x1 - 6;
    if (hinge_r > hinge_l) {
        RECT hinge_rc{hinge_l, panel_top, hinge_r, panel_bot};
        HBRUSH hinge_br = CreateSolidBrush(RGB(228, 232, 238));
        FillRect(memdc, &hinge_rc, hinge_br);
        DeleteObject(hinge_br);
    }
    HPEN spine_pen = CreatePen(PS_SOLID, 1, RGB(165, 175, 190));
    HGDIOBJ old_pen = SelectObject(memdc, spine_pen);
    MoveToEx(memdc, split_px, panel_top + 2, nullptr);
    LineTo(memdc, split_px, panel_bot - 2);
    SelectObject(memdc, old_pen);
    DeleteObject(spine_pen);

    // Top headers: 特色功能 / 宠物乐园 centered above L.origin_y
    const int hdr_w = std::max(110, static_cast<int>(std::lround(700.0 * s)));
    const int hdr_top = panel_top + 3;
    const int hdr_bot = L.origin_y - 4;
    const int left_cx = (left_x1 + left_x2) / 2;
    const int right_cx = (right_x1 + right_x2) / 2;
    RECT hdr_l{left_cx - hdr_w / 2, hdr_top, left_cx + hdr_w / 2, hdr_bot};
    RECT hdr_r{right_cx - hdr_w / 2, hdr_top, right_cx + hdr_w / 2, hdr_bot};

    draw_round_box(memdc, hdr_l, 10, 10, RGB(255, 245, 210), RGB(230, 165, 65), 1);
    SelectObject(memdc, f_header);
    SetTextColor(memdc, RGB(215, 75, 45));
    DrawTextW(memdc, L"特色功能", -1, &hdr_l, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    draw_round_box(memdc, hdr_r, 10, 10, RGB(242, 255, 222), RGB(115, 185, 75), 1);
    SetTextColor(memdc, RGB(45, 145, 55));
    DrawTextW(memdc, L"宠物乐园", -1, &hdr_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Left panel white inner tray behind feature cards
    draw_round_box(memdc,
                   {L.bx_to_px(m.left_cards.x1) - 3, L.by_to_py(m.left_cards.y1) - 2,
                    L.bx_to_px(m.left_cards.x2) + 3, L.by_to_py(m.left_cards.y2) + 3},
                   8, 8, RGB(244, 249, 255), RGB(145, 190, 228), 1);

    // Right panel: Pet Park green backdrop wrapping m.pet_park
    RECT pet_bg{L.bx_to_px(m.pet_park.x1) - 4, L.by_to_py(m.pet_park.y1) - 2,
                L.bx_to_px(m.pet_park.x2) + 4, L.by_to_py(m.pet_park.y2) + 4};
    draw_round_box(memdc, pet_bg, 12, 12, RGB(194, 234, 138), RGB(118, 182, 72), 1);

    // Decorative park paths computed proportionally inside pet_bg
    const int pw = pet_bg.right - pet_bg.left;
    const int ph = pet_bg.bottom - pet_bg.top;
    HPEN path_pen = CreatePen(PS_SOLID, std::max(6, static_cast<int>(std::lround(46.0 * s))), RGB(236, 220, 178));
    old_pen = SelectObject(memdc, path_pen);
    MoveToEx(memdc, pet_bg.left + pw * 18 / 100, pet_bg.top + ph * 26 / 100, nullptr);
    LineTo(memdc,   pet_bg.left + pw * 50 / 100, pet_bg.top + ph * 44 / 100);
    LineTo(memdc,   pet_bg.left + pw * 82 / 100, pet_bg.top + ph * 30 / 100);
    MoveToEx(memdc, pet_bg.left + pw * 50 / 100, pet_bg.top + ph * 44 / 100, nullptr);
    LineTo(memdc,   pet_bg.left + pw * 24 / 100, pet_bg.top + ph * 80 / 100);
    MoveToEx(memdc, pet_bg.left + pw * 50 / 100, pet_bg.top + ph * 44 / 100, nullptr);
    LineTo(memdc,   pet_bg.left + pw * 60 / 100, pet_bg.top + ph * 82 / 100);
    SelectObject(memdc, old_pen);
    DeleteObject(path_pen);

    // Right panel: 权威词典 shelf & title badge in gap between pet_park.y2 and dicts.y1
    const int dict_shelf_top = L.by_to_py(m.pet_park.y2) + 9;
    const int dict_shelf_bot = L.by_to_py(m.dicts.y2) + 6;
    const int dict_x1 = L.bx_to_px(m.dicts.x1) - 5;
    const int dict_x2 = L.bx_to_px(m.dicts.x2) + 5;
    draw_round_box(memdc, {dict_x1, dict_shelf_top, dict_x2, dict_shelf_bot}, 8, 8, RGB(236, 246, 255), RGB(145, 190, 228), 1);

    const int dict_hdr_w = std::max(96, static_cast<int>(std::lround(560.0 * s)));
    const int dict_hdr_cx = (dict_x1 + dict_x2) / 2;
    const int dict_hdr_top = dict_shelf_top + 4;
    const int dict_hdr_bot = std::max(dict_hdr_top + 18, L.by_to_py(m.dicts.y1) - 6);
    RECT dict_hdr{dict_hdr_cx - dict_hdr_w / 2, dict_hdr_top, dict_hdr_cx + dict_hdr_w / 2, dict_hdr_bot};
    draw_round_box(memdc, dict_hdr, 8, 8, RGB(255, 246, 215), RGB(225, 170, 70), 1);
    SelectObject(memdc, f_section);
    SetTextColor(memdc, RGB(195, 85, 35));
    DrawTextW(memdc, L"权威词典", -1, &dict_hdr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Right panel: Keyboard cream tray wrapping m.keyboard
    draw_round_box(memdc,
                   {L.bx_to_px(m.keyboard.x1) - 5, L.by_to_py(m.keyboard.y1) - 5,
                    L.bx_to_px(m.keyboard.x2) + 5, L.by_to_py(m.keyboard.y2) + 5},
                   10, 10, RGB(248, 244, 214), RGB(195, 185, 130), 1);

    // Prompt banners in gap between m.main_max_y and L.bbar_top
    const int banner_top = L.by_to_py(m.main_max_y) + 8;
    const int banner_bot = L.bbar_top - 5;
    if (banner_bot > banner_top + 10) {
        RECT p_l{left_x1, banner_top, left_x2, banner_bot};
        RECT p_r{right_x1, banner_top, right_x2, banner_bot};
        draw_round_box(memdc, p_l, 6, 6, RGB(140, 195, 238), RGB(105, 160, 210), 1);
        draw_round_box(memdc, p_r, 6, 6, RGB(140, 195, 238), RGB(105, 160, 210), 1);
        SelectObject(memdc, f_small);
        SetTextColor(memdc, RGB(255, 255, 255));
        DrawTextW(memdc, L"请翻开书本居中靠下平放", -1, &p_l, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawTextW(memdc, L"请注意用笔垂直点击书本", -1, &p_r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Bottom bar trays wrapping m.left_bbar and m.right_bbar
    draw_round_box(memdc,
                   {L.bx_to_px(m.left_bbar.x1) - 4, L.bbar_top - 2,
                    L.bx_to_px(m.left_bbar.x2) + 4, L.bbar_bottom + 2},
                   6, 6, RGB(195, 224, 248), RGB(115, 165, 210), 1);
    draw_round_box(memdc,
                   {L.bx_to_px(m.right_bbar.x1) - 4, L.bbar_top - 2,
                    L.bx_to_px(m.right_bbar.x2) + 4, L.bbar_bottom + 2},
                   6, 6, RGB(195, 224, 248), RGB(115, 165, 210), 1);

    // Track Pet Park multi-rect buildings (key_id -> union HRGN + bounding box)
    struct PetGroup {
        uint16_t key_id = 0;
        HRGN rgn = nullptr;
        RECT bounds{99999, 99999, -99999, -99999};
    };
    PetGroup pet_groups[7]{};
    int pet_count = 0;

    // Draw all single-rect zones at exact L.bx_to_px / L.by_to_py coordinates; accumulate Pet Park polygons
    for (const auto& z : disp->panel_keys()) {
        ZoneVisual v = get_zone_visual(z.key_id);
        int x1 = L.bx_to_px(z.x1);
        int x2 = L.bx_to_px(z.x2);
        int y1 = L.by_to_py(z.y1);
        int y2 = L.by_to_py(z.y2);

        if (v.group == 3) {
            int idx = -1;
            for (int i = 0; i < pet_count; ++i) {
                if (pet_groups[i].key_id == z.key_id) { idx = i; break; }
            }
            if (idx < 0 && pet_count < 7) {
                idx = pet_count++;
                pet_groups[idx].key_id = z.key_id;
            }
            if (idx >= 0) {
                HRGN part = CreateRectRgn(x1, y1, x2, y2);
                if (!pet_groups[idx].rgn) {
                    pet_groups[idx].rgn = part;
                } else {
                    CombineRgn(pet_groups[idx].rgn, pet_groups[idx].rgn, part, RGN_OR);
                    DeleteObject(part);
                }
                pet_groups[idx].bounds.left   = std::min<LONG>(pet_groups[idx].bounds.left, x1);
                pet_groups[idx].bounds.top    = std::min<LONG>(pet_groups[idx].bounds.top, y1);
                pet_groups[idx].bounds.right  = std::max<LONG>(pet_groups[idx].bounds.right, x2);
                pet_groups[idx].bounds.bottom = std::max<LONG>(pet_groups[idx].bounds.bottom, y2);
            }
            continue;
        }

        if (v.group == 6 || z.y1 >= m.bottom_min_y) {
            RECT brc{x1 + 1, L.bbar_top + 2, x2 - 1, L.bbar_bottom - 2};
            if (z.key_id >= '0' && z.key_id <= '9') {
                draw_round_box(memdc, brc, 6, 6, RGB(236, 246, 255), RGB(115, 165, 215), 1);
                SetTextColor(memdc, RGB(30, 75, 130));
                SelectObject(memdc, f_kbd);
            } else {
                draw_round_box(memdc, brc, 6, 6, v.fill, v.border, 1);
                SetTextColor(memdc, v.text);
                SelectObject(memdc, f_bbar);
            }
            wchar_t lbl[32]{};
            format_zone_label(z, lbl, 32, true);
            DrawTextW(memdc, lbl, -1, &brc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            continue;
        }

        if (v.group == 1) {
            // Left vertical category tabs
            RECT trc{x1 + 1, y1 + 1, x2 - 1, y2 - 1};
            draw_round_box(memdc, trc, 8, 8, v.fill, v.border, 1);
            SelectObject(memdc, f_tab);
            SetTextColor(memdc, v.text);
            RECT calc_rc{0, 0, trc.right - trc.left - 4, 0};
            DrawTextW(memdc, v.label, -1, &calc_rc, DT_CENTER | DT_CALCRECT);
            int th = calc_rc.bottom - calc_rc.top;
            int ty = trc.top + std::max<int>(2, (trc.bottom - trc.top - th) / 2);
            RECT txt_rc{trc.left + 2, ty, trc.right - 2, std::min<LONG>(trc.bottom - 2, ty + th)};
            DrawTextW(memdc, v.label, -1, &txt_rc, DT_CENTER);
        } else if (v.group == 2) {
            // Left feature cards with colored top accent bar + subtle tinted emblem area
            RECT crc{x1 + 2, y1 + 2, x2 - 2, y2 - 2};
            draw_round_box(memdc, crc, 8, 8, v.fill, v.border, 1);
            int ch_card = crc.bottom - crc.top;
            int bar_h = std::max(7, ch_card / 8);
            RECT top_bar{crc.left + 3, crc.top + 3, crc.right - 3, crc.top + 3 + bar_h};
            draw_round_box(memdc, top_bar, 4, 4, v.accent, v.accent, 1);

            int lbl_h = std::max(18, ch_card * 26 / 100);
            RECT emblem_rc{crc.left + 6, top_bar.bottom + 4, crc.right - 6, crc.bottom - lbl_h - 2};
            if (emblem_rc.bottom > emblem_rc.top + 6) {
                draw_round_box(memdc, emblem_rc, 6, 6, RGB(255, 255, 255), v.border, 1);
            }
            SelectObject(memdc, f_card);
            SetTextColor(memdc, v.text);
            RECT lbl_rc{crc.left + 2, crc.bottom - lbl_h, crc.right - 2, crc.bottom - 2};
            DrawTextW(memdc, v.label, -1, &lbl_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        } else if (v.group == 4) {
            // Right dictionary books
            RECT drc{x1 + 2, y1 + 2, x2 - 2, y2 - 2};
            draw_round_box(memdc, drc, 5, 5, v.fill, v.border, 1);
            int spine_w = std::max<int>(5, (drc.right - drc.left) / 11);
            RECT spine{drc.left + 2, drc.top + 2, drc.left + 2 + spine_w, drc.bottom - 2};
            HBRUSH sp_br = CreateSolidBrush(v.border);
            FillRect(memdc, &spine, sp_br);
            DeleteObject(sp_br);

            int band_h = std::max<int>(7, (drc.bottom - drc.top) / 10);
            RECT band{spine.right + 2, drc.top + 5, drc.right - 4, drc.top + 5 + band_h};
            HBRUSH bd_br = CreateSolidBrush(v.accent);
            FillRect(memdc, &band, bd_br);
            DeleteObject(bd_br);

            SelectObject(memdc, f_dict);
            SetTextColor(memdc, v.text);
            RECT area_rc{spine.right + 2, band.bottom + 4, drc.right - 3, drc.bottom - 4};
            RECT calc_rc{0, 0, std::max(10, static_cast<int>(area_rc.right - area_rc.left)), 0};
            DrawTextW(memdc, v.label, -1, &calc_rc, DT_CENTER | DT_WORDBREAK | DT_CALCRECT);
            int th = calc_rc.bottom - calc_rc.top;
            int ty = area_rc.top + std::max(0, static_cast<int>((area_rc.bottom - area_rc.top - th) / 2));
            RECT txt_rc{area_rc.left, ty, area_rc.right, std::min<LONG>(area_rc.bottom, ty + th)};
            DrawTextW(memdc, v.label, -1, &txt_rc, DT_CENTER | DT_WORDBREAK);
        } else {
            // Keyboard keys
            RECT krc{x1 + 1, y1 + 1, x2 - 1, y2 - 1};
            COLORREF fill = v.fill;
            COLORREF border = v.border;
            COLORREF txt_col = v.text;
            if (z.key_id >= '0' && z.key_id <= '9') {
                fill = RGB(252, 253, 232);
                border = RGB(175, 180, 140);
                txt_col = RGB(45, 55, 45);
            } else if (z.key_id >= 'a' && z.key_id <= 'z') {
                fill = RGB(255, 254, 245);
                border = RGB(185, 180, 150);
                txt_col = RGB(45, 48, 55);
            }
            draw_round_box(memdc, krc, 6, 6, fill, border, 1);
            SelectObject(memdc, (z.key_id < 128 && z.key_id != 14 && z.key_id != 15 && z.key_id != 21 && z.key_id != 25 && z.key_id != 32 && z.key_id != 8) ? f_kbd : f_small);
            SetTextColor(memdc, txt_col);
            wchar_t lbl[32]{};
            format_zone_label(z, lbl, 32, true);
            DrawTextW(memdc, lbl, -1, &krc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    // Draw Pet Park grouped polygons + dynamically sized pill labels
    for (int i = 0; i < pet_count; ++i) {
        if (!pet_groups[i].rgn) continue;
        ZoneVisual v = get_zone_visual(pet_groups[i].key_id);
        HBRUSH fbr = CreateSolidBrush(v.fill);
        HBRUSH bbr = CreateSolidBrush(v.border);
        FillRgn(memdc, pet_groups[i].rgn, fbr);
        FrameRgn(memdc, pet_groups[i].rgn, bbr, 1, 1);
        DeleteObject(fbr);
        DeleteObject(bbr);
        DeleteObject(pet_groups[i].rgn);

        SelectObject(memdc, f_pet);
        SIZE sz{};
        GetTextExtentPoint32W(memdc, v.label, static_cast<int>(std::wcslen(v.label)), &sz);
        int pill_w = sz.cx + 14;
        int pill_h = std::max<int>(18, sz.cy + 6);
        int cx = (pet_groups[i].bounds.left + pet_groups[i].bounds.right) / 2;
        int cy = (pet_groups[i].bounds.top + pet_groups[i].bounds.bottom) / 2;
        RECT pill{cx - pill_w / 2, cy - pill_h / 2, cx + pill_w / 2, cy + pill_h / 2};
        draw_round_box(memdc, pill, pill_h / 2, pill_h / 2, RGB(255, 252, 240), v.border, 1);
        SetTextColor(memdc, v.text);
        DrawTextW(memdc, v.label, -1, &pill, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Last click marker at exact forward-mapped coordinates
    if (disp->last_board_x() >= 0 && disp->last_board_y() >= 0) {
        int px = L.bx_to_px(disp->last_board_x());
        int py = (disp->last_board_y() >= m.bottom_min_y)
                     ? ((L.bbar_top + L.bbar_bottom) / 2)
                     : L.by_to_py(disp->last_board_y());
        HPEN mark_pen = CreatePen(PS_SOLID, 2, RGB(225, 35, 35));
        old_pen = SelectObject(memdc, mark_pen);
        HGDIOBJ old_brush = SelectObject(memdc, GetStockObject(NULL_BRUSH));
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
    RECT status_rc{0, L.status_top, cw, ch};
    HBRUSH status_bg = CreateSolidBrush(RGB(230, 234, 240));
    FillRect(memdc, &status_rc, status_bg);
    DeleteObject(status_bg);

    wchar_t status_buf[192]{};
    if (disp->last_board_x() >= 0) {
        const wchar_t* side = (disp->last_board_x() < m.split_x) ? L"左板" : L"右板";
        wchar_t zone_info[96]{};
        if (lookup_panel_zone_name(disp, disp->last_board_x(), disp->last_board_y(), zone_info, 96)) {
            std::swprintf(status_buf, 192,
                          L" %s | %s | 坐标: (%d, %d) (%.1f mm, %.1f mm)",
                          side, zone_info, disp->last_board_x(), disp->last_board_y(),
                          disp->last_board_x() / 10.0, disp->last_board_y() / 10.0);
        } else {
            std::swprintf(status_buf, 192,
                          L" %s | 空白区域 | 坐标: (%d, %d) (%.1f mm, %.1f mm)",
                          side, disp->last_board_x(), disp->last_board_y(),
                          disp->last_board_x() / 10.0, disp->last_board_y() / 10.0);
        }
    } else {
        std::swprintf(status_buf, 192,
                      L" 点击左板/右板功能区模拟点读笔触点 (总尺寸: %.1f x %.1f mm, 已加载 %zu 个功能区)",
                      (m.max_x - m.min_x) / 10.0, (m.max_y - m.min_y) / 10.0,
                      disp->panel_keys().size());
    }
    SelectObject(memdc, f_status);
    SetTextColor(memdc, RGB(35, 40, 48));
    DrawTextW(memdc, status_buf, -1, &status_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(memdc, old_font);
    DeleteObject(f_header);
    DeleteObject(f_section);
    DeleteObject(f_card);
    DeleteObject(f_tab);
    DeleteObject(f_pet);
    DeleteObject(f_kbd);
    DeleteObject(f_small);
    DeleteObject(f_bbar);
    DeleteObject(f_dict);
    DeleteObject(f_status);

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
    if (msg == WM_GETMINMAXINFO) {
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        mmi->ptMinTrackSize.x = 560;
        mmi->ptMinTrackSize.y = 470;
        return 0;
    }
    if (msg == WM_SIZE) {
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    if (disp) {
        RECT client{};
        GetClientRect(hwnd, &client);
        const BoardLayout L = compute_board_layout(client.right - client.left, client.bottom - client.top, disp->board_metrics());
        int px = static_cast<int>(static_cast<short>(LOWORD(lp)));
        int py = static_cast<int>(static_cast<short>(HIWORD(lp)));
        int32_t bx = L.px_to_bx(px);
        int32_t by = L.py_to_by(py);

        if (msg == WM_LBUTTONDOWN &&
            px >= L.origin_x - 2 && px <= L.origin_x + L.active_w + 2 &&
            py >= L.origin_y && py <= L.bbar_bottom) {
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
    board_metrics_ = BoardMetrics{};

    FILE* f = std::fopen("extracted\\B\\ne260_panelkey.bin", "rb");
    if (!f) {
        f = std::fopen("..\\extracted\\B\\ne260_panelkey.bin", "rb");
    }
    if (!f) {
        wchar_t exe_path[MAX_PATH]{};
        DWORD len = GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            wchar_t* slash = std::wcsrchr(exe_path, L'\\');
            if (slash) {
                *slash = L'\0';
                wchar_t probe[MAX_PATH]{};
                std::swprintf(probe, MAX_PATH, L"%s\\extracted\\B\\ne260_panelkey.bin", exe_path);
                f = _wfopen(probe, L"rb");
                if (!f) {
                    std::swprintf(probe, MAX_PATH, L"%s\\..\\extracted\\B\\ne260_panelkey.bin", exe_path);
                    f = _wfopen(probe, L"rb");
                }
            }
        }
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

    if (panel_keys_.empty()) return;

    auto init_bounds = [](BoardBounds& b) {
        b = {99999, 99999, -99999, -99999};
    };
    auto expand_bounds = [](BoardBounds& b, const PanelKeyZone& z) {
        b.x1 = std::min<int32_t>(b.x1, z.x1);
        b.y1 = std::min<int32_t>(b.y1, z.y1);
        b.x2 = std::max<int32_t>(b.x2, z.x2);
        b.y2 = std::max<int32_t>(b.y2, z.y2);
    };
    auto valid_bounds = [](const BoardBounds& b) {
        return b.x2 > b.x1 && b.y2 > b.y1;
    };

    BoardMetrics m{};
    m.min_x = 99999; m.max_x = -99999;
    m.min_y = 99999; m.max_y = -99999;
    m.left_min_x = 99999; m.left_max_x = -99999;
    m.right_min_x = 99999; m.right_max_x = -99999;
    m.main_max_y = -99999;
    m.bottom_min_y = 99999; m.bottom_max_y = -99999;
    init_bounds(m.left_tabs);
    init_bounds(m.left_cards);
    init_bounds(m.pet_park);
    init_bounds(m.dicts);
    init_bounds(m.keyboard);
    init_bounds(m.left_bbar);
    init_bounds(m.right_bbar);

    for (const auto& z : panel_keys_) {
        m.min_x = std::min<int32_t>(m.min_x, z.x1);
        m.max_x = std::max<int32_t>(m.max_x, z.x2);
        m.min_y = std::min<int32_t>(m.min_y, z.y1);
        m.max_y = std::max<int32_t>(m.max_y, z.y2);

        const bool is_left = (z.x2 <= BOARD_SPLIT_X);
        if (is_left) {
            m.left_min_x = std::min<int32_t>(m.left_min_x, z.x1);
            m.left_max_x = std::max<int32_t>(m.left_max_x, z.x2);
        } else {
            m.right_min_x = std::min<int32_t>(m.right_min_x, z.x1);
            m.right_max_x = std::max<int32_t>(m.right_max_x, z.x2);
        }

        const bool is_bbar = (z.y1 >= 2500) || ((z.y2 - z.y1) <= 80 && z.y1 > 2000);
        if (is_bbar) {
            m.bottom_min_y = std::min<int32_t>(m.bottom_min_y, z.y1);
            m.bottom_max_y = std::max<int32_t>(m.bottom_max_y, z.y2);
            expand_bounds(is_left ? m.left_bbar : m.right_bbar, z);
        } else {
            m.main_max_y = std::max<int32_t>(m.main_max_y, z.y2);
            ZoneVisual v = get_zone_visual(z.key_id);
            if (v.group == 1) expand_bounds(m.left_tabs, z);
            else if (v.group == 2) expand_bounds(m.left_cards, z);
            else if (v.group == 3) expand_bounds(m.pet_park, z);
            else if (v.group == 4) expand_bounds(m.dicts, z);
            else expand_bounds(m.keyboard, z);
        }
    }

    if (m.left_max_x > m.left_min_x && m.right_min_x < m.right_max_x) {
        m.split_x = (m.left_max_x + m.right_min_x) / 2;
    }
    if (!valid_bounds(m.left_tabs))  m.left_tabs  = BoardMetrics{}.left_tabs;
    if (!valid_bounds(m.left_cards)) m.left_cards = BoardMetrics{}.left_cards;
    if (!valid_bounds(m.pet_park))   m.pet_park   = BoardMetrics{}.pet_park;
    if (!valid_bounds(m.dicts))      m.dicts      = BoardMetrics{}.dicts;
    if (!valid_bounds(m.keyboard))   m.keyboard   = BoardMetrics{}.keyboard;
    if (!valid_bounds(m.left_bbar))  m.left_bbar  = BoardMetrics{}.left_bbar;
    if (!valid_bounds(m.right_bbar)) m.right_bbar = BoardMetrics{}.right_bbar;
    if (m.bottom_min_y >= m.bottom_max_y) {
        m.bottom_min_y = 2615;
        m.bottom_max_y = 2646;
    }
    if (m.main_max_y <= m.min_y) m.main_max_y = 2442;
    board_metrics_ = m;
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

    const BoardMetrics& m = board_metrics_;
    const double span_x = std::max<double>(1.0, static_cast<double>(m.max_x - m.min_x));
    const double main_span_y = std::max<double>(1.0, static_cast<double>(m.bottom_min_y - m.min_y));
    const double target_scale = 0.20;
    const int pad_x = 10;
    const int header_h = 22;
    const int pad_bottom = 6;
    const double bbar_virtual_units = 120.0;

    int client_w = 2 * pad_x + static_cast<int>(std::lround(span_x * target_scale));
    int client_h = header_h + static_cast<int>(std::lround((main_span_y + bbar_virtual_units) * target_scale)) + pad_bottom + BOARD_STATUS_H;

    RECT work{};
    DWORD style = WS_OVERLAPPEDWINDOW;
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        const int max_win_w = static_cast<int>((work.right - work.left) * 0.92);
        const int max_win_h = static_cast<int>((work.bottom - work.top) * 0.92);
        RECT test_rc{0, 0, client_w, client_h};
        AdjustWindowRect(&test_rc, style, FALSE);
        int chrome_w = (test_rc.right - test_rc.left) - client_w;
        int chrome_h = (test_rc.bottom - test_rc.top) - client_h;
        if ((test_rc.right - test_rc.left) > max_win_w || (test_rc.bottom - test_rc.top) > max_win_h) {
            double s_w = std::max(200, max_win_w - chrome_w - 2 * pad_x) / span_x;
            double s_h = std::max(200, max_win_h - chrome_h - header_h - pad_bottom - BOARD_STATUS_H) / (main_span_y + bbar_virtual_units);
            double s = std::max(0.12, std::min(s_w, s_h));
            client_w = 2 * pad_x + static_cast<int>(std::lround(span_x * s));
            client_h = header_h + static_cast<int>(std::lround((main_span_y + bbar_virtual_units) * s)) + pad_bottom + BOARD_STATUS_H;
        }
    }

    RECT rc{0, 0, client_w, client_h};
    AdjustWindowRect(&rc, style, FALSE);
    const int win_w = rc.right - rc.left;
    const int win_h = rc.bottom - rc.top;

    if (work.right > work.left) {
        if (x + win_w > work.right) x = std::max<int>(work.left, work.right - win_w);
        if (y + win_h > work.bottom) y = std::max<int>(work.top, work.bottom - win_h);
        if (x < work.left) x = work.left;
        if (y < work.top) y = work.top;
    }

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"NE260 \u6A21\u62DF\u70B9\u8BFB\u677F (\u5DE6\u677F + \u53F3\u677F)", style,
        x, y, win_w, win_h,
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
            uint8_t r5 = static_cast<uint8_t>((px >> 11) & 0x1Fu);
            uint8_t g6 = static_cast<uint8_t>((px >> 5) & 0x3Fu);
            uint8_t b5 = static_cast<uint8_t>(px & 0x1Fu);
            uint8_t r = static_cast<uint8_t>((r5 << 3) | (r5 >> 2));
            uint8_t g = static_cast<uint8_t>((g6 << 2) | (g6 >> 4));
            uint8_t b = static_cast<uint8_t>((b5 << 3) | (b5 >> 2));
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
