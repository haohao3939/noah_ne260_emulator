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

struct BoardBounds {
    int32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;
};

struct BoardMetrics {
    int32_t min_x = 0, max_x = 3452;
    int32_t min_y = 0, max_y = 2646;
    int32_t split_x = 1726;
    int32_t left_min_x = 0, left_max_x = 1602;
    int32_t right_min_x = 1865, right_max_x = 3452;
    int32_t main_max_y = 2442;
    int32_t bottom_min_y = 2615, bottom_max_y = 2646;
    BoardBounds left_tabs{0, 0, 190, 2430};
    BoardBounds left_cards{210, 0, 1602, 2442};
    BoardBounds pet_park{1890, 0, 3452, 990};
    BoardBounds dicts{1865, 1245, 3452, 1640};
    BoardBounds keyboard{1876, 1706, 3452, 2440};
    BoardBounds left_bbar{0, 2615, 1602, 2646};
    BoardBounds right_bbar{1898, 2615, 3452, 2646};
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
    static constexpr int32_t BOARD_STATUS_H = 26;

    bool board_mouse_down() const { return board_mouse_down_; }
    void set_board_mouse_down(bool d) { board_mouse_down_ = d; }
    int32_t last_board_x() const { return last_board_x_; }
    int32_t last_board_y() const { return last_board_y_; }
    void set_last_board_pos(int32_t x, int32_t y) { last_board_x_ = x; last_board_y_ = y; }
    const std::vector<PanelKeyZone>& panel_keys() const { return panel_keys_; }
    const BoardMetrics& board_metrics() const { return board_metrics_; }

private:
    void load_panel_keys();
    bool init_keypad_window(int x, int y);
    bool init_board_window(int x, int y);

    std::vector<uint32_t> pixels_; // 320x240 BGRA (0x00RRGGBB)
    std::deque<InputEvent> events_;
    std::vector<PanelKeyZone> panel_keys_;
    BoardMetrics board_metrics_{};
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
