#pragma once

#include <cstdint>
#include <string>
#include <vector>

class ArmCpu;
class AudioHle;
class LcdDisplay;
class MemoryBus;
class VfsHle;

struct IMFSourceReader;

class VideoHle {
public:
    VideoHle();
    ~VideoHle();

    void install(ArmCpu& cpu, VfsHle& vfs, AudioHle& audio, LcdDisplay& display);
    void close();
    void seek_ms(uint32_t ms);
    bool decode_frame_to_fb(MemoryBus& mem, LcdDisplay& display,
                            const std::wstring& avi_path, uint32_t pts_ms,
                            int dst_x, int dst_y, int dst_w, int dst_h, uint32_t pc);

private:
    bool com_init_ = false;
    bool mf_init_ = false;
    IMFSourceReader* reader_ = nullptr;
    std::wstring opened_path_;
    uint32_t src_w_ = 0;
    uint32_t src_h_ = 0;
    int32_t stride_ = 0;
    uint32_t last_ts_ms_ = 0;
    bool eof_ = false;
    std::vector<uint8_t> frame_bgra_;
};
