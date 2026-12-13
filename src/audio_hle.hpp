#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class ArmCpu;
class MemoryBus;
class VfsHle;

class AudioHle {
public:
    AudioHle() = default;
    ~AudioHle();

    void set_enabled(bool enabled) { enabled_ = enabled; }
    void install(ArmCpu& cpu, VfsHle& vfs);
    void poll(MemoryBus& mem);
    void stop();
    void stop_record();
    bool dispatch_record_callback(ArmCpu& cpu);
    uint32_t current_time_ms() const;
    bool is_video_streaming() const { return video_streaming_; }
    void seek_video_ms(uint32_t ms);

private:
    bool enabled_ = true;
    bool playing_ = false;
    bool using_mci_ = false;
    bool is_fcmp3_ = false;
    bool video_streaming_ = false;
    bool video_paused_ = false;
    uint32_t track_seq_ = 0;
    uint64_t last_poll_ms_ = 0;
    uint64_t play_start_ms_ = 0;
    uint32_t paused_elapsed_ms_ = 0;
    uint32_t headless_time_ms_ = 0;
    std::wstring current_temp_path_;

    // Persistent waveOut + Media Foundation audio thread
    void start_audio_thread();
    void stop_audio_thread();
    void audio_thread_main();
    std::thread audio_thread_;
    std::mutex audio_mtx_;
    std::atomic<bool> thread_stop_{false};
    std::atomic<bool> track_ended_{false};
    uint64_t cmd_gen_ = 0;
    std::wstring pending_path_;
    bool pending_is_temp_ = false;
    bool pending_repeat_ = false;
    bool pending_stop_ = false;
    bool audio_paused_ = false;
    int64_t pending_seek_ms_ = -1;

    // Microphone recording (Win32 waveIn)
    static constexpr size_t kRecNumBufs = 4;
    static constexpr uint32_t kRecBufBytes = 2048;
    void start_record(MemoryBus& mem);
    bool recording_ = false;
    bool rec_paused_ = false;
    uint64_t rec_start_ms_ = 0;
    uint32_t rec_paused_ms_ = 0;
    uint32_t rec_fetch_cb_ = 0;
    uint32_t rec_end_cb_ = 0;
    uint32_t rec_sample_rate_ = 8000;
    uint16_t rec_channels_ = 1;
    uint16_t rec_bits_ = 16;
    void* wave_in_ = nullptr;
    std::array<void*, kRecNumBufs> rec_hdrs_{};
    std::array<std::vector<uint8_t>, kRecNumBufs> rec_bufs_;
};
