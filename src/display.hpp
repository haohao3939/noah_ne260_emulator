#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

class MemoryBus;

struct InputEvent {
    enum class Kind { Touch, Key, Board };
    Kind kind = Kind::Touch;
    uint32_t type = 0; // Touch: 1=down, 0=up, 2=move | Key/Board: 1=down, 2=up
    int32_t x = 0;     // Touch x, Key ID, or Board x (0..3452)
    int32_t y = 0;     // Touch y, or Board y (0..2646)
};

struct PanelKeyZone {
    uint16_t x1 = 0, y1 = 0, x2 = 0, y2 = 0, key_id = 0;
};

class LcdDisplay {
public:
    static constexpr uint32_t WIDTH = 320;
    static constexpr uint32_t HEIGHT = 240;

    LcdDisplay();
    ~LcdDisplay();

    bool init_window(int scale = 2, const char* title = "Noah NE260 Emulator (320x240)");
    bool pump_events();
    void present();

    void update_from_rgb565(MemoryBus& mem, uint32_t fb_va, uint32_t width, uint32_t height, uint32_t pc);
    bool save_bmp(const std::string& path) const;

    void push_event(const InputEvent& ev) { events_.push_back(ev); }
    bool pop_event(InputEvent& out);

    uint64_t frame_count() const { return frame_count_; }
    uint32_t last_non_black_pixels() const { return non_black_pixels_; }
    uint32_t fb_base() const { return fb_base_; }
    int scale() const { return scale_; }
    bool mouse_down() const { return mouse_down_; }
    void set_mouse_down(bool d) { mouse_down_ = d; }

    static constexpr int32_t BOARD_MAX_X = 3452;
    static constexpr int32_t BOARD_MAX_Y = 2646;
    static constexpr int32_t BOARD_SPLIT_X = 1726;
    static constexpr int32_t BOARD_SCALE = 5; // 5 board units per pixel -> 690x529 canvas
    static constexpr int32_t BOARD_CANVAS_W = BOARD_MAX_X / BOARD_SCALE; // 690
    static constexpr int32_t BOARD_CANVAS_H = BOARD_MAX_Y / BOARD_SCALE; // 529
    static constexpr int32_t BOARD_STATUS_H = 26;

    bool board_mouse_down() const { return board_mouse_down_; }
    void set_board_mouse_down(bool d) { board_mouse_down_ = d; }
    int32_t last_board_x() const { return last_board_x_; }
    int32_t last_board_y() const { return last_board_y_; }
    void set_last_board_pos(int32_t x, int32_t y) { last_board_x_ = x; last_board_y_ = y; }
    const std::vector<PanelKeyZone>& panel_keys() const { return panel_keys_; }

private:
    void load_panel_keys();
    bool init_keypad_window(int x, int y);
    bool init_board_window(int x, int y);

    std::vector<uint32_t> pixels_; // 320x240 BGRA (0x00RRGGBB)
    std::deque<InputEvent> events_;
    std::vector<PanelKeyZone> panel_keys_;
    uint32_t fb_base_ = 0;
    uint64_t frame_count_ = 0;
    uint32_t non_black_pixels_ = 0;

    void* hwnd_ = nullptr;
    void* key_hwnd_ = nullptr;
    void* board_hwnd_ = nullptr;
    int scale_ = 2;
    bool closed_ = false;
    bool mouse_down_ = false;
    bool board_mouse_down_ = false;
    int32_t last_board_x_ = -1;
    int32_t last_board_y_ = -1;
};
