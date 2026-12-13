#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>

#include "audio_hle.hpp"
#include "arm_cpu.hpp"
#include "memory.hpp"
#include "vfs_hle.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <deque>
#include <filesystem>
#include <vector>

namespace fs = std::filesystem;

namespace {

const wchar_t* detect_extension(const std::vector<uint8_t>& data, uint8_t media_type, size_t& trim_offset) {
    trim_offset = 0;
    if (data.size() >= 12 &&
        data[0] == 'R' && data[1] == 'I' && data[2] == 'F' && data[3] == 'F' &&
        data[8] == 'W' && data[9] == 'A' && data[10] == 'V' && data[11] == 'E') {
        return L".wav";
    }
    if (data.size() >= 4 &&
        data[0] == 'M' && data[1] == 'T' && data[2] == 'h' && data[3] == 'd') {
        return L".mid";
    }
    if (data.size() >= 3 &&
        data[0] == 'I' && data[1] == 'D' && data[2] == '3') {
        return L".mp3";
    }
    size_t scan_end = std::min<size_t>(data.size(), 4096u);
    for (size_t i = 0; i + 3 < scan_end; ++i) {
        if (data[i] == 0xFFu && (data[i + 1] & 0xE0u) == 0xE0u &&
            (data[i + 1] & 0x06u) != 0x00u && (data[i + 2] & 0xF0u) != 0xF0u) {
            trim_offset = i;
            return L".mp3";
        }
    }
    if (media_type == 4u) return L".wav";
    if (media_type == 8u) return L".mid";
    return L".mp3";
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace

AudioHle::~AudioHle() {
    stop();
    stop_audio_thread();
}

void AudioHle::start_audio_thread() {
    if (!enabled_ || audio_thread_.joinable()) {
        return;
    }
    thread_stop_.store(false);
    audio_thread_ = std::thread(&AudioHle::audio_thread_main, this);
}

void AudioHle::stop_audio_thread() {
    if (audio_thread_.joinable()) {
        thread_stop_.store(true);
        audio_thread_.join();
    }
}

void AudioHle::stop() {
    stop_record();
    if (using_mci_) {
        mciSendStringW(L"stop ne260_snd", nullptr, 0, nullptr);
        mciSendStringW(L"close ne260_snd", nullptr, 0, nullptr);
        using_mci_ = false;
    }
    if (playing_) {
        std::lock_guard<std::mutex> lk(audio_mtx_);
        pending_stop_ = true;
        pending_path_.clear();
        pending_seek_ms_ = -1;
        ++cmd_gen_;
        playing_ = false;
    }
    track_ended_.store(false);
    is_fcmp3_ = false;
    video_streaming_ = false;
    video_paused_ = false;
    paused_elapsed_ms_ = 0;
    if (!current_temp_path_.empty()) {
        std::error_code ec;
        fs::remove(current_temp_path_, ec);
        current_temp_path_.clear();
    }
}

void AudioHle::install(ArmCpu& cpu, VfsHle& vfs) {
    if (enabled_) {
        start_audio_thread();
    }
    auto play_bytes = [this](const std::vector<uint8_t>& data, int16_t repeat,
                             uint8_t media_type, const char* src_tag) {
        size_t trim_offset = 0;
        const wchar_t* ext = detect_extension(data, media_type, trim_offset);
        char hex_buf[32]{};
        size_t pos = 0;
        for (size_t i = 0; i < std::min<size_t>(data.size(), 8u); ++i) {
            pos += static_cast<size_t>(std::snprintf(hex_buf + pos, sizeof(hex_buf) - pos,
                                                     i == 0 ? "%02x" : " %02x", data[i]));
        }
        std::printf("[AUDIO] %s: %zu bytes, type=%u, repeat=%d, ext=%ls, trim=%zu, head=[%s]\n",
                    src_tag, data.size(), static_cast<unsigned>(media_type),
                    static_cast<int>(repeat), ext, trim_offset, hex_buf);
        if (!enabled_ || data.size() <= trim_offset) {
            return;
        }
        stop();

        std::error_code ec;
        fs::path tmp_dir = fs::absolute(L"emu_overlay\\audio_tmp", ec);
        fs::create_directories(tmp_dir, ec);
        std::wstring fname = L"track_" + std::to_wstring(++track_seq_) + ext;
        fs::path tmp_file = tmp_dir / fname;

        FILE* fp = _wfopen(tmp_file.c_str(), L"wb");
        if (!fp) {
            std::printf("[AUDIO WARN] Failed to write temp file\n");
            return;
        }
        std::fwrite(data.data() + trim_offset, 1, data.size() - trim_offset, fp);
        std::fclose(fp);

        if (std::wcscmp(ext, L".mid") == 0) {
            current_temp_path_ = tmp_file.wstring();
            std::wstring open_cmd = L"open \"" + current_temp_path_ + L"\" alias ne260_snd";
            MCIERROR err = mciSendStringW(open_cmd.c_str(), nullptr, 0, nullptr);
            if (err != 0) {
                wchar_t err_msg[256]{};
                mciGetErrorStringW(err, err_msg, 256);
                std::printf("[AUDIO WARN] MCI open error=%u (%ls)\n", static_cast<unsigned>(err), err_msg);
                fs::remove(current_temp_path_, ec);
                current_temp_path_.clear();
                return;
            }
            const wchar_t* play_cmd = (repeat < 0) ? L"play ne260_snd repeat" : L"play ne260_snd";
            mciSendStringW(L"set ne260_snd time format milliseconds", nullptr, 0, nullptr);
            err = mciSendStringW(play_cmd, nullptr, 0, nullptr);
            if (err != 0) {
                wchar_t err_msg[256]{};
                mciGetErrorStringW(err, err_msg, 256);
                std::printf("[AUDIO WARN] MCI play error=%u (%ls)\n", static_cast<unsigned>(err), err_msg);
                mciSendStringW(L"close ne260_snd", nullptr, 0, nullptr);
                fs::remove(current_temp_path_, ec);
                current_temp_path_.clear();
                return;
            }
            using_mci_ = true;
            playing_ = true;
            last_poll_ms_ = GetTickCount64();
            return;
        }

        start_audio_thread();
        {
            std::lock_guard<std::mutex> lk(audio_mtx_);
            pending_path_ = tmp_file.wstring();
            pending_is_temp_ = true;
            pending_repeat_ = (repeat < 0);
            pending_stop_ = false;
            audio_paused_ = false;
            pending_seek_ms_ = -1;
            ++cmd_gen_;
        }
        track_ended_.store(false);
        playing_ = true;
        last_poll_ms_ = GetTickCount64();
    };

    // 0x300ea594: Speaker/battery voltage check (polls GPIO 23 15x; returning 0 blocks ALL audio in
    // FCMP3_Play, Fwl_AudioPlayFromBuffer, Fwl_AudioPlayFromFile, PlayVoiceStart, and MP3 player).
    // Clear low-battery audio block flag at *(0x30d968a0 + 0x0c) = 0x30d968ac and return 1 (OK).
    cpu.add_hook(0x300ea594u, [](ArmCpu& c) -> bool {
        c.mem().write8(0x30d968acu, 0u, c.pc());
        c.set_reg(0, 1u);
        c.return_from_call();
        return true;
    });

    // 0x3026b778: _AKSD_PlayFromBuffer(buf_va, size, repeat, media_type)
    cpu.add_hook(0x3026b778u, [this, &vfs, play_bytes](ArmCpu& c) -> bool {
        uint32_t buf_va = c.reg(0);
        uint32_t size = std::min<uint32_t>(c.reg(1), 16u * 1024u * 1024u);
        int16_t repeat = static_cast<int16_t>(c.reg(2) & 0xFFFFu);
        uint8_t media_type = static_cast<uint8_t>(c.reg(3) & 0xFFu);
        bool from_video = (c.reg(14) == 0x30068ba4u);
        bool from_fcmp3 = (c.reg(14) == 0x3004690cu);

        if (from_video) {
            stop();
            video_streaming_ = true;
            video_paused_ = false;
            is_fcmp3_ = false;
            play_start_ms_ = GetTickCount64();
            headless_time_ms_ = 0;
            std::printf("[AUDIO] VideoAudioStart: size=%u, type=%u\n",
                        size, static_cast<unsigned>(media_type));
            if (enabled_ && !vfs.last_opened_avi_path().empty()) {
                start_audio_thread();
                {
                    std::lock_guard<std::mutex> lk(audio_mtx_);
                    pending_path_ = vfs.last_opened_avi_path();
                    pending_is_temp_ = false;
                    pending_repeat_ = false;
                    pending_stop_ = false;
                    audio_paused_ = false;
                    pending_seek_ms_ = -1;
                    ++cmd_gen_;
                }
                track_ended_.store(false);
                playing_ = true;
                last_poll_ms_ = GetTickCount64();
            }
            c.mem().write8(0x3032f0dcu, 1u, c.pc());
            c.mem().write8(0x3032f0e4u, media_type, c.pc());
            c.mem().write8(0x3032f0e5u, 1u, c.pc());
            c.mem().write8(0x3032f0e3u, 0u, c.pc());
            c.mem().write32(0x3032f0f4u, 0u, c.pc());
            c.mem().write32(0x3032f0f8u, 0u, c.pc());
            c.mem().write32(0x3032c13cu, 0u, c.pc());
            c.set_reg(0, 0u);
            c.return_from_call();
            return true;
        }

        std::vector<uint8_t> data(size);
        for (uint32_t i = 0; i < size; ++i) {
            data[i] = c.mem().read8(buf_va + i, c.pc());
        }
        if (from_fcmp3) {
            uint32_t p_fcmp3 = c.mem().read32(0x303280a8u, c.pc());
            if (p_fcmp3 != 0) {
                uint32_t fd = c.mem().read32(p_fcmp3 + 0x1acu, c.pc());
                uint32_t cur_pos = c.mem().read32(p_fcmp3 + 0x1b8u, c.pc());
                uint32_t end_pos = c.mem().read32(p_fcmp3 + 0x1bcu, c.pc());
                if (end_pos > cur_pos) {
                    uint32_t tail_file_pos = static_cast<uint32_t>(vfs.current_fd_pos(fd));
                    std::vector<uint8_t> tail;
                    if (vfs.read_bytes_from_fd(fd, end_pos - cur_pos, tail)) {
                        // Decrypt tail in-place matching 0x30047408 + 0x302be54c
                        uint8_t flag_w = c.mem().read8(0x30d96fe6u, c.pc());
                        if (flag_w != 0x77u) {
                            uint8_t xor_key = c.mem().read8(p_fcmp3 + 0x1a4u, c.pc());
                            if (xor_key != 0u) {
                                for (uint8_t& b : tail) {
                                    b ^= xor_key;
                                }
                            }
                        } else {
                            constexpr uint32_t kCtx = 0x30e1b740u;
                            uint32_t mode = c.mem().read32(kCtx + 0x0u, c.pc());
                            uint32_t max_pos = c.mem().read32(kCtx + 0x4u, c.pc());
                            uint32_t min_pos = c.mem().read32(kCtx + 0x80u, c.pc());
                            if (tail_file_pos >= min_pos && tail_file_pos <= max_pos &&
                                tail_file_pos + tail.size() <= max_pos) {
                                if (mode == 1u) {
                                    uint8_t k = c.mem().read8(kCtx + 0xacu, c.pc());
                                    for (uint8_t& b : tail) b ^= k;
                                } else if (mode == 2u) {
                                    uint8_t k = static_cast<uint8_t>(
                                        c.mem().read8(kCtx + 0xacu, c.pc()) ^
                                        c.mem().read8(kCtx + 0xadu, c.pc()));
                                    for (uint8_t& b : tail) b ^= k;
                                } else if (mode == 3u) {
                                    uint8_t k = c.mem().read8(kCtx + 0xacu, c.pc());
                                    for (uint8_t& b : tail) b ^= k;
                                    uint32_t cnt = std::min<uint32_t>(c.mem().read32(kCtx + 0x8u, c.pc()), 64u);
                                    for (uint32_t j = 0; j < cnt; ++j) {
                                        uint32_t off = c.mem().read32(kCtx + 0x0cu + j * 4u, c.pc());
                                        if (off >= tail_file_pos && off < tail_file_pos + tail.size()) {
                                            tail[off - tail_file_pos] ^= k;
                                        }
                                    }
                                }
                            }
                        }
                        data.insert(data.end(), tail.begin(), tail.end());
                    }
                }
            }
        }
        play_bytes(data, repeat, media_type, "PlayFromBuffer");

        is_fcmp3_ = from_fcmp3;
        video_streaming_ = false;
        video_paused_ = false;
        play_start_ms_ = GetTickCount64();
        headless_time_ms_ = 0;
        bool active = enabled_ && playing_;
        c.mem().write8(0x3032f0dcu, active ? 1u : 0u, c.pc());
        c.mem().write8(0x3032f0e4u, active ? media_type : 0u, c.pc());
        c.mem().write8(0x3032f0e5u, active ? 1u : 0u, c.pc());
        c.mem().write8(0x3032f0e3u, active ? 0u : 1u, c.pc());
        if (from_fcmp3) {
            c.mem().write8(0x30328b54u, active ? 0u : 1u, c.pc());
        } else {
            c.mem().write8(0x30328b58u, active ? 0u : 1u, c.pc());
        }
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3026c02c: _AKSD_Play(fd, file_len, repeat, media_type)
    cpu.add_hook(0x3026c02cu, [this, &vfs, play_bytes](ArmCpu& c) -> bool {
        uint32_t fd = c.reg(0);
        uint32_t file_len = c.reg(1);
        int16_t repeat = static_cast<int16_t>(c.reg(2) & 0xFFFFu);
        uint8_t media_type = static_cast<uint8_t>(c.reg(3) & 0xFFu);

        std::wstring host_path = vfs.get_fd_path(fd);
        uint64_t fd_pos = vfs.current_fd_pos(fd);
        bool direct_stream = false;
        if (enabled_ && !host_path.empty() && fd_pos == 0) {
            std::wstring ext = fs::path(host_path).extension().wstring();
            for (wchar_t& ch : ext) {
                if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
            }
            if (ext == L".mp3" || ext == L".wav" || ext == L".wma" ||
                ext == L".aac" || ext == L".m4a" || ext == L".flac") {
                direct_stream = true;
            }
        }

        if (direct_stream) {
            std::error_code ec;
            std::wstring abs_path = fs::absolute(host_path, ec).wstring();
            if (ec || abs_path.empty()) abs_path = host_path;
            stop();
            start_audio_thread();
            {
                std::lock_guard<std::mutex> lk(audio_mtx_);
                pending_path_ = abs_path;
                pending_is_temp_ = false;
                pending_repeat_ = (repeat < 0);
                pending_stop_ = false;
                audio_paused_ = false;
                pending_seek_ms_ = -1;
                ++cmd_gen_;
            }
            track_ended_.store(false);
            playing_ = true;
            last_poll_ms_ = GetTickCount64();
            std::printf("[AUDIO] PlayFromFile(direct): len=%u, type=%u, repeat=%d, path=%s\n",
                        file_len, static_cast<unsigned>(media_type),
                        static_cast<int>(repeat), wide_to_utf8(abs_path).c_str());
        } else {
            std::vector<uint8_t> data;
            vfs.read_bytes_from_fd(fd, file_len, data);
            play_bytes(data, repeat, media_type, "PlayFromFile");
        }

        is_fcmp3_ = false;
        video_streaming_ = false;
        video_paused_ = false;
        play_start_ms_ = GetTickCount64();
        headless_time_ms_ = 0;
        bool active = enabled_ && playing_;
        c.mem().write8(0x3032f0dcu, active ? 1u : 0u, c.pc());
        c.mem().write8(0x3032f0e4u, active ? media_type : 0u, c.pc());
        c.mem().write8(0x3032f0e5u, active ? 1u : 0u, c.pc());
        c.mem().write8(0x3032f0e3u, active ? 0u : 1u, c.pc());
        c.mem().write8(0x30328b58u, active ? 0u : 1u, c.pc());
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3026c8ec: _AKSD_Stop()
    cpu.add_hook(0x3026c8ecu, [this](ArmCpu& c) -> bool {
        if (playing_ || video_streaming_) {
            std::printf("[AUDIO] Stop (fcmp3=%d, video=%d)\n", is_fcmp3_ ? 1 : 0, video_streaming_ ? 1 : 0);
        }
        bool was_rec = recording_;
        uint32_t end_cb = rec_end_cb_;
        stop();
        c.mem().write8(0x3032f0dcu, 0u, c.pc());
        c.mem().write8(0x3032f0e4u, 0u, c.pc());
        c.mem().write8(0x3032f0e5u, 0u, c.pc());
        c.mem().write8(0x3032f0e3u, 1u, c.pc());
        c.mem().write8(0x3032f0feu, 0u, c.pc());
        if (was_rec && end_cb != 0u) {
            std::printf("[MIC] _AKSD_Stop -> invoking end_cb=0x%08x\n", end_cb);
            c.set_reg(15, end_cb);
            return true;
        }
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3026fd4c: _AKSD_GetBufFreeSpace(uint32_t* out_free) called by FCMP3_PlayTimer
    cpu.add_hook(0x3026fd4cu, [this](ArmCpu& c) -> bool {
        uint32_t out_va = c.reg(0);
        if (enabled_ && playing_) {
            if (out_va != 0) c.mem().write32(out_va, 0u, c.pc());
            c.set_reg(0, 0u); // Still playing via MCI; keep waiting
        } else {
            if (out_va != 0) c.mem().write32(out_va, 32768u, c.pc());
            c.set_reg(0, 1u); // Finished (or headless); let FCMP3_PlayTimer drain & call FCMP3_End
        }
        c.return_from_call();
        return true;
    });

    // 0x3026fdfc: _AKSD_WriteRingBuf(const void* buf, uint32_t len) called by FCMP3_PlayTimer
    cpu.add_hook(0x3026fdfcu, [](ArmCpu& c) -> bool {
        c.set_reg(0, c.reg(1)); // Pretend all bytes accepted
        c.return_from_call();
        return true;
    });

    // 0x300474d0 (inside FCMP3_FeedLoop, after p_FCMP3_Play != NULL check):
    // While MCI is still playing in GUI mode (and no end flag requested), return cleanly (0x3004781c).
    // Once MCI finishes (or end flag is set, or headless), set r4 = 0x303280a8 (&p_FCMP3_Play)
    // and jump to 0x300477c4 (stops PlayTimer & calls FCMP3_End -> end_handler).
    cpu.add_hook(0x300474d0u, [this](ArmCpu& c) -> bool {
        bool end_req = (c.mem().read8(0x30328b54u, c.pc()) != 0u);
        if (end_req && is_fcmp3_ && playing_) {
            stop();
            c.mem().write8(0x3032f0dcu, 0u, c.pc());
            c.mem().write8(0x3032f0e4u, 0u, c.pc());
            c.mem().write8(0x3032f0e5u, 0u, c.pc());
            c.mem().write8(0x3032f0e3u, 1u, c.pc());
        }
        if (enabled_ && playing_ && !end_req) {
            c.set_reg(15, 0x3004781cu);
        } else {
            c.set_reg(4, 0x303280a8u);
            c.set_reg(15, 0x300477c4u);
        }
        return true;
    });

    // 0x30047850: FCMP3_SetEndFlag() — guest requests FCMP3_Play to stop immediately
    cpu.add_hook(0x30047850u, [this](ArmCpu& c) -> bool {
        c.mem().write8(0x30328b54u, 1u, c.pc());
        if (is_fcmp3_ && playing_) {
            std::printf("[AUDIO] FCMP3_SetEndFlag -> stopped MCI\n");
            stop();
            c.mem().write8(0x3032f0dcu, 0u, c.pc());
            c.mem().write8(0x3032f0e4u, 0u, c.pc());
            c.mem().write8(0x3032f0e5u, 0u, c.pc());
            c.mem().write8(0x3032f0e3u, 1u, c.pc());
        }
        c.return_from_call();
        return true;
    });

    // 0x30270354: _AKSD_IsPlaying() -> 0 if stopped, else media_type (0x3032f0e4)
    cpu.add_hook(0x30270354u, [this](ArmCpu& c) -> bool {
        uint32_t ret = (enabled_ && playing_)
            ? c.mem().read8(0x3032f0e4u, c.pc())
            : 0u;
        c.set_reg(0, ret);
        c.return_from_call();
        return true;
    });

    // 0x30270378: _AKSD_SetNextAudioChunk (used by VD_Audio* in AVIPlayer)
    cpu.add_hook(0x30270378u, [](ArmCpu& c) -> bool {
        c.mem().write32(0x3032f0f4u, 0u, c.pc());
        c.mem().write32(0x3032f0f8u, 0u, c.pc());
        c.set_reg(0, 1u);
        c.return_from_call();
        return true;
    });

    // 0x302703c8: _AKSD_IsAudioChunkFree
    cpu.add_hook(0x302703c8u, [](ArmCpu& c) -> bool {
        c.set_reg(0, 1u);
        c.return_from_call();
        return true;
    });

    // 0x3026cf4c: _AKSD_GetCurTime(uint32_t* out_ms)
    cpu.add_hook(0x3026cf4cu, [this](ArmCpu& c) -> bool {
        uint32_t cur_ms = 0;
        if (!enabled_) {
            headless_time_ms_ += 40u;
            cur_ms = headless_time_ms_;
        } else if (video_paused_) {
            cur_ms = paused_elapsed_ms_;
        } else if (playing_ || video_streaming_) {
            cur_ms = static_cast<uint32_t>(GetTickCount64() - play_start_ms_);
        }
        uint32_t out_va = c.reg(0);
        if (out_va != 0) {
            c.mem().write32(out_va, cur_ms, c.pc());
        }
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3026cb6c: _AKSD_Pause()
    cpu.add_hook(0x3026cb6cu, [this](ArmCpu& c) -> bool {
        if (recording_ && !rec_paused_) {
            rec_paused_ms_ = static_cast<uint32_t>(GetTickCount64() - rec_start_ms_);
            rec_paused_ = true;
            if (wave_in_) {
                waveInStop(static_cast<HWAVEIN>(wave_in_));
            }
        } else if (playing_ || video_streaming_) {
            paused_elapsed_ms_ = static_cast<uint32_t>(GetTickCount64() - play_start_ms_);
            video_paused_ = true;
            if (using_mci_) {
                mciSendStringW(L"pause ne260_snd", nullptr, 0, nullptr);
            } else if (playing_) {
                std::lock_guard<std::mutex> lk(audio_mtx_);
                audio_paused_ = true;
            }
        }
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3026cc98: _AKSD_Resume()
    cpu.add_hook(0x3026cc98u, [this](ArmCpu& c) -> bool {
        if (recording_ && rec_paused_) {
            rec_start_ms_ = GetTickCount64() - rec_paused_ms_;
            rec_paused_ = false;
            if (wave_in_) {
                waveInStart(static_cast<HWAVEIN>(wave_in_));
            }
        } else if (video_paused_) {
            play_start_ms_ = GetTickCount64() - paused_elapsed_ms_;
            video_paused_ = false;
            if (using_mci_) {
                mciSendStringW(L"resume ne260_snd", nullptr, 0, nullptr);
            } else if (playing_) {
                std::lock_guard<std::mutex> lk(audio_mtx_);
                audio_paused_ = false;
            }
        }
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3026e398: _AKSD_GetTotalTime(fd, file_len, media_type, uint32_t* out_ms)
    cpu.add_hook(0x3026e398u, [&vfs](ArmCpu& c) -> bool {
        uint32_t fd = c.reg(0);
        uint32_t file_len = c.reg(1);
        uint32_t out_ms_va = c.reg(3);
        std::vector<uint8_t> hdr;
        if (vfs.read_bytes_from_fd(fd, 64u, hdr) && hdr.size() >= 44u &&
            hdr[0] == 'R' && hdr[1] == 'I' && hdr[2] == 'F' && hdr[3] == 'F' &&
            hdr[8] == 'W' && hdr[9] == 'A' && hdr[10] == 'V' && hdr[11] == 'E') {
            auto rd32 = [&](size_t off) -> uint32_t {
                return static_cast<uint32_t>(hdr[off]) |
                       (static_cast<uint32_t>(hdr[off + 1]) << 8) |
                       (static_cast<uint32_t>(hdr[off + 2]) << 16) |
                       (static_cast<uint32_t>(hdr[off + 3]) << 24);
            };
            uint32_t avg_bps = rd32(28u);
            uint32_t data_size = rd32(40u);
            if (data_size == 0u && file_len > 44u) {
                data_size = file_len - 44u;
            }
            if (avg_bps == 0u) {
                avg_bps = 16000u;
            }
            uint32_t total_ms = static_cast<uint32_t>((static_cast<uint64_t>(data_size) * 1000ull) / avg_bps);
            if (data_size > 0u && total_ms == 0u) {
                total_ms = 1000u;
            }
            if (out_ms_va != 0u) {
                c.mem().write32(out_ms_va, total_ms, c.pc());
            }
            std::printf("[AUDIO] GetTotalTime(WAV): fd=%u len=%u -> %u ms\n", fd, file_len, total_ms);
            c.set_reg(0, 0u);
            c.return_from_call();
            return true;
        }
        if (file_len > 0u) {
            uint32_t total_ms = 0u;
            std::wstring host_path = vfs.get_fd_path(fd);
            if (!host_path.empty()) {
                std::error_code ec;
                std::wstring abs_path = fs::absolute(host_path, ec).wstring();
                if (ec || abs_path.empty()) abs_path = host_path;
                IMFSourceReader* reader = nullptr;
                if (SUCCEEDED(MFCreateSourceReaderFromURL(abs_path.c_str(), nullptr, &reader)) && reader) {
                    PROPVARIANT pv;
                    PropVariantInit(&pv);
                    if (SUCCEEDED(reader->GetPresentationAttribute(
                            static_cast<DWORD>(MF_SOURCE_READER_MEDIASOURCE),
                            MF_PD_DURATION, &pv))) {
                        if (pv.vt == VT_UI8 || pv.vt == VT_I8) {
                            total_ms = static_cast<uint32_t>(pv.uhVal.QuadPart / 10000ULL);
                        }
                    }
                    PropVariantClear(&pv);
                    reader->Release();
                }
            }
            if (total_ms == 0u) {
                total_ms = static_cast<uint32_t>((static_cast<uint64_t>(file_len) * 1000ull) / 16000ull);
            }
            if (total_ms < 1000u) {
                total_ms = 1000u;
            }
            if (out_ms_va != 0u) {
                c.mem().write32(out_ms_va, total_ms, c.pc());
            }
            std::printf("[AUDIO] GetTotalTime(MF): fd=%u len=%u -> %u ms\n", fd, file_len, total_ms);
            c.set_reg(0, 0u);
            c.return_from_call();
            return true;
        }
        return false;
    });

    // 0x30270a2c: _AKSD_GetRecordTime() -> elapsed ms
    cpu.add_hook(0x30270a2cu, [this](ArmCpu& c) -> bool {
        uint32_t ms = 0u;
        if (recording_) {
            ms = rec_paused_ ? rec_paused_ms_ : static_cast<uint32_t>(GetTickCount64() - rec_start_ms_);
        }
        c.set_reg(0, ms);
        c.return_from_call();
        return true;
    });

    // 0x30271388: _AKSD_SetRecordCallBack(fetch_cb, end_cb)
    cpu.add_hook(0x30271388u, [this](ArmCpu& c) -> bool {
        rec_fetch_cb_ = c.reg(0);
        rec_end_cb_ = c.reg(1);
        std::printf("[MIC] SetRecordCallBack: fetch=0x%08x, end=0x%08x\n",
                    rec_fetch_cb_, rec_end_cb_);
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x30270b04: _AKSD_StartRecord()
    cpu.add_hook(0x30270b04u, [this](ArmCpu& c) -> bool {
        start_record(c.mem());
        c.mem().write8(0x3032f0e5u, 1u, c.pc());
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x30270ba0: _AKSD_StopRecord()
    cpu.add_hook(0x30270ba0u, [this](ArmCpu& c) -> bool {
        uint32_t end_cb = rec_end_cb_;
        bool was_rec = recording_;
        stop_record();
        c.mem().write8(0x3032f0e5u, 0u, c.pc());
        c.mem().write8(0x3032f0feu, 0u, c.pc());
        c.mem().write8(0x3032f0e4u, 0u, c.pc());
        if (was_rec && end_cb != 0u) {
            c.set_reg(15, end_cb); // Tail-call rec_end_cb; returns to _AKSD_StopRecord's caller
            return true;
        }
        c.set_reg(0, 0u);
        c.return_from_call();
        return true;
    });

    // 0x3006e0ec (inside AudioPlayer_Handle): when stopped (play_status == 1) or total_time == 0
    // without explicit end flags, skip the cur_time >= total_time check (0 >= 0) so pressing Stop
    // does not repeatedly invoke AudioPlayer_Switch -> "AudioPlayer_FetchNextFile exception 1".
    cpu.add_hook(0x3006e0ecu, [](ArmCpu& c) -> bool {
        uint32_t p_player = c.mem().read32(0x30328ce4u, c.pc());
        if (p_player != 0u) {
            uint32_t play_status = c.mem().read32(p_player + 0x80cu, c.pc());
            uint32_t total_time = c.mem().read32(p_player + 0x824u, c.pc());
            uint8_t end1 = c.mem().read8(p_player + 0x31c4u, c.pc());
            uint8_t end2 = c.mem().read8(p_player + 0x31c5u, c.pc());
            if (play_status == 1u || (total_time == 0u && !(end1 != 0u && end2 != 0u))) {
                c.set_reg(15, 0x3006e158u);
                return true;
            }
        }
        return false;
    });

    // 0x3006db74 (inside AudioPlayer timer check): same guard against cur_time(0) >= total_time(0) while stopped.
    cpu.add_hook(0x3006db74u, [](ArmCpu& c) -> bool {
        uint32_t p_player = c.mem().read32(0x30328ce4u, c.pc());
        if (p_player != 0u) {
            uint32_t play_status = c.mem().read32(p_player + 0x80cu, c.pc());
            uint32_t total_time = c.mem().read32(p_player + 0x824u, c.pc());
            uint16_t end_pair = c.mem().read16(p_player + 0x31c4u, c.pc());
            if (play_status == 1u || (total_time == 0u && end_pair != 0x0101u)) {
                c.set_reg(15, 0x3006dbccu);
                return true;
            }
        }
        return false;
    });
}

void AudioHle::poll(MemoryBus& mem) {
    if (!enabled_ || !playing_) {
        return;
    }

    bool ended = false;
    if (using_mci_) {
        uint64_t now = GetTickCount64();
        if (now - last_poll_ms_ < 100ull) {
            return;
        }
        last_poll_ms_ = now;
        wchar_t mode_buf[64]{};
        MCIERROR err = mciSendStringW(L"status ne260_snd mode", mode_buf, 64, nullptr);
        ended = (err != 0 || std::wcsstr(mode_buf, L"stopped") != nullptr);
    } else {
        ended = track_ended_.exchange(false);
    }

    if (ended) {
        if (video_streaming_) {
            if (using_mci_) {
                mciSendStringW(L"stop ne260_snd", nullptr, 0, nullptr);
                mciSendStringW(L"close ne260_snd", nullptr, 0, nullptr);
                using_mci_ = false;
            }
            playing_ = false;
            video_streaming_ = false;
            mem.write8(0x3032f0dcu, 0u, 0u);
            mem.write8(0x3032f0e4u, 0u, 0u);
            mem.write8(0x3032f0e5u, 0u, 0u);
            mem.write8(0x3032f0e3u, 1u, 0u);
            mem.write32(0x3032c13cu, 1u, 0u);
            std::printf("[AUDIO] Video audio ended\n");
            return;
        }
        bool was_fcmp3 = is_fcmp3_ || (mem.read32(0x303280a8u, 0u) != 0);
        stop();
        mem.write8(0x3032f0dcu, 0u, 0u);
        mem.write8(0x3032f0e4u, 0u, 0u);
        mem.write8(0x3032f0e5u, 0u, 0u);
        mem.write8(0x3032f0e3u, 1u, 0u);
        if (was_fcmp3) {
            mem.write8(0x30328b54u, 1u, 0u);
        } else {
            mem.write8(0x30328b58u, 1u, 0u);
            uint32_t p_player = mem.read32(0x30328ce4u, 0u);
            if (p_player != 0u && mem.read32(p_player + 0x80cu, 0u) != 1u) {
                mem.write8(p_player + 0x31c4u, 1u, 0u);
                mem.write8(p_player + 0x31c5u, 1u, 0u);
            }
        }
        std::printf("[AUDIO] Ended (fcmp3=%d)\n", was_fcmp3 ? 1 : 0);
    }
}

uint32_t AudioHle::current_time_ms() const {
    if (!enabled_) {
        return headless_time_ms_;
    }
    if (video_paused_) {
        return paused_elapsed_ms_;
    }
    if (playing_ || video_streaming_) {
        return static_cast<uint32_t>(GetTickCount64() - play_start_ms_);
    }
    return 0u;
}

void AudioHle::seek_video_ms(uint32_t ms) {
    if (!video_streaming_) {
        return;
    }
    play_start_ms_ = GetTickCount64() - ms;
    paused_elapsed_ms_ = ms;
    if (enabled_ && playing_) {
        if (using_mci_) {
            wchar_t cmd[128]{};
            if (video_paused_) {
                std::swprintf(cmd, 128, L"seek ne260_snd to %u", ms);
            } else {
                std::swprintf(cmd, 128, L"play ne260_snd from %u", ms);
            }
            mciSendStringW(cmd, nullptr, 0, nullptr);
        } else {
            std::lock_guard<std::mutex> lk(audio_mtx_);
            pending_seek_ms_ = static_cast<int64_t>(ms);
        }
    }
}

void AudioHle::start_record(MemoryBus& mem) {
    stop();

    uint32_t sr = mem.read32(0x303280f4u + 0x18u, 0u);
    rec_sample_rate_ = (sr >= 8000u && sr <= 48000u) ? sr : 8000u;
    uint16_t ch = mem.read16(0x303280f4u + 0x16u, 0u);
    rec_channels_ = (ch == 1u || ch == 2u) ? ch : 1u;
    uint16_t bits = mem.read16(0x303280f4u + 0x22u, 0u);
    rec_bits_ = (bits == 8u || bits == 16u) ? bits : 16u;

    if (!enabled_) {
        std::printf("[MIC] Recording skipped (headless/disabled)\n");
        return;
    }

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = rec_channels_;
    wfx.nSamplesPerSec = rec_sample_rate_;
    wfx.wBitsPerSample = rec_bits_;
    wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8u));
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    HWAVEIN hwi = nullptr;
    MMRESULT res = waveInOpen(&hwi, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL);
    if (res != MMSYSERR_NOERROR || !hwi) {
        std::printf("[MIC WARN] waveInOpen failed (err=%u)\n", static_cast<unsigned>(res));
        return;
    }
    wave_in_ = hwi;

    for (size_t i = 0; i < kRecNumBufs; ++i) {
        rec_bufs_[i].assign(kRecBufBytes, 0u);
        auto* hdr = new WAVEHDR{};
        hdr->lpData = reinterpret_cast<LPSTR>(rec_bufs_[i].data());
        hdr->dwBufferLength = kRecBufBytes;
        rec_hdrs_[i] = hdr;
        waveInPrepareHeader(hwi, hdr, sizeof(WAVEHDR));
        waveInAddBuffer(hwi, hdr, sizeof(WAVEHDR));
    }

    res = waveInStart(hwi);
    if (res != MMSYSERR_NOERROR) {
        std::printf("[MIC WARN] waveInStart failed (err=%u)\n", static_cast<unsigned>(res));
        stop_record();
        return;
    }

    recording_ = true;
    rec_paused_ = false;
    rec_paused_ms_ = 0;
    rec_start_ms_ = GetTickCount64();
    std::printf("[MIC] Recording started: %u Hz, %u ch, %u-bit, fetch_cb=0x%08x, end_cb=0x%08x\n",
                rec_sample_rate_, static_cast<unsigned>(rec_channels_),
                static_cast<unsigned>(rec_bits_), rec_fetch_cb_, rec_end_cb_);
}

void AudioHle::stop_record() {
    if (wave_in_) {
        HWAVEIN hwi = static_cast<HWAVEIN>(wave_in_);
        waveInStop(hwi);
        waveInReset(hwi);
        for (size_t i = 0; i < kRecNumBufs; ++i) {
            if (rec_hdrs_[i]) {
                auto* hdr = static_cast<WAVEHDR*>(rec_hdrs_[i]);
                waveInUnprepareHeader(hwi, hdr, sizeof(WAVEHDR));
                delete hdr;
                rec_hdrs_[i] = nullptr;
            }
        }
        waveInClose(hwi);
        wave_in_ = nullptr;
    }
    if (recording_) {
        std::printf("[MIC] Recording stopped\n");
    }
    recording_ = false;
    rec_paused_ = false;
    rec_paused_ms_ = 0;
}

bool AudioHle::dispatch_record_callback(ArmCpu& c) {
    if (!recording_ || rec_paused_ || !wave_in_ || rec_fetch_cb_ == 0u) {
        return false;
    }
    HWAVEIN hwi = static_cast<HWAVEIN>(wave_in_);
    for (size_t i = 0; i < kRecNumBufs; ++i) {
        auto* hdr = static_cast<WAVEHDR*>(rec_hdrs_[i]);
        if (hdr && (hdr->dwFlags & WHDR_DONE)) {
            uint32_t bytes = hdr->dwBytesRecorded;
            if (bytes > 0u) {
                if (bytes > kRecBufBytes) bytes = kRecBufBytes;
                constexpr uint32_t kRecScratchVa = 0x00008000u;
                for (uint32_t j = 0; j < bytes; ++j) {
                    c.mem().write8(kRecScratchVa + j, rec_bufs_[i][j], c.pc());
                }
                hdr->dwFlags &= ~WHDR_DONE;
                hdr->dwBytesRecorded = 0;
                waveInAddBuffer(hwi, hdr, sizeof(WAVEHDR));

                c.set_reg(0, kRecScratchVa);
                c.set_reg(1, bytes);
                c.set_reg(14, 0x30065614u);
                c.set_reg(15, rec_fetch_cb_);
                return true;
            }
            hdr->dwFlags &= ~WHDR_DONE;
            hdr->dwBytesRecorded = 0;
            waveInAddBuffer(hwi, hdr, sizeof(WAVEHDR));
        }
    }
    return false;
}

void AudioHle::audio_thread_main() {
    HRESULT hr_com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool com_init = (hr_com == S_OK || hr_com == S_FALSE);
    bool mf_init = SUCCEEDED(MFStartup(MF_VERSION));

    constexpr uint32_t kOutRate = 44100u;
    constexpr uint16_t kOutCh = 2u;
    constexpr uint16_t kOutBits = 16u;
    constexpr size_t kNumBufs = 4;
    constexpr size_t kFramesPerBuf = 1024;
    constexpr size_t kSamplesPerBuf = kFramesPerBuf * kOutCh;
    constexpr DWORD kBytesPerBuf = static_cast<DWORD>(kSamplesPerBuf * sizeof(int16_t));

    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = kOutCh;
    wfx.nSamplesPerSec = kOutRate;
    wfx.wBitsPerSample = kOutBits;
    wfx.nBlockAlign = static_cast<WORD>(kOutCh * (kOutBits / 8u));
    wfx.nAvgBytesPerSec = kOutRate * wfx.nBlockAlign;

    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT hwo = nullptr;
    MMRESULT res = waveOutOpen(&hwo, WAVE_MAPPER, &wfx,
                               reinterpret_cast<DWORD_PTR>(evt), 0, CALLBACK_EVENT);
    if (res != MMSYSERR_NOERROR || !hwo) {
        std::printf("[AUDIO WARN] waveOutOpen failed (err=%u)\n", static_cast<unsigned>(res));
        if (evt) CloseHandle(evt);
        if (mf_init) MFShutdown();
        if (com_init) CoUninitialize();
        return;
    }

    std::array<WAVEHDR, kNumBufs> hdrs{};
    std::array<std::vector<int16_t>, kNumBufs> bufs;
    for (size_t i = 0; i < kNumBufs; ++i) {
        bufs[i].assign(kSamplesPerBuf, 0);
        hdrs[i].lpData = reinterpret_cast<LPSTR>(bufs[i].data());
        hdrs[i].dwBufferLength = kBytesPerBuf;
        waveOutPrepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
        waveOutWrite(hwo, &hdrs[i], sizeof(WAVEHDR));
    }

    IMFSourceReader* reader = nullptr;
    std::wstring active_path;
    bool active_is_temp = false;
    bool active_repeat = false;
    uint32_t src_rate = kOutRate;
    uint32_t src_ch = kOutCh;
    uint32_t src_bits = kOutBits;
    std::deque<int16_t> pcm_q;
    double resample_pos = 0.0;
    uint64_t last_cmd_gen = 0;

    auto close_reader = [&]() {
        if (reader) {
            reader->Release();
            reader = nullptr;
        }
        if (active_is_temp && !active_path.empty()) {
            std::error_code ec;
            fs::remove(active_path, ec);
        }
        active_path.clear();
        active_is_temp = false;
        active_repeat = false;
        pcm_q.clear();
        resample_pos = 0.0;
    };

    auto open_reader = [&](const std::wstring& path, bool is_temp, bool repeat) -> bool {
        close_reader();
        if (!mf_init || path.empty()) return false;

        HRESULT hr = MFCreateSourceReaderFromURL(path.c_str(), nullptr, &reader);
        if (FAILED(hr) || !reader) {
            std::printf("[AUDIO WARN] MFCreateSourceReaderFromURL failed hr=0x%08lx\n",
                        static_cast<unsigned long>(hr));
            close_reader();
            return false;
        }

        IMFMediaType* mt = nullptr;
        hr = MFCreateMediaType(&mt);
        if (SUCCEEDED(hr) && mt) {
            mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
            hr = reader->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), nullptr, mt);
            mt->Release();
        }
        if (FAILED(hr)) {
            std::printf("[AUDIO WARN] SetCurrentMediaType(PCM) failed hr=0x%08lx\n",
                        static_cast<unsigned long>(hr));
            close_reader();
            return false;
        }

        IMFMediaType* cur_mt = nullptr;
        if (SUCCEEDED(reader->GetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM), &cur_mt)) && cur_mt) {
            UINT32 sr = 0, ch = 0, bps = 0;
            if (SUCCEEDED(cur_mt->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sr)) && sr > 0) {
                src_rate = sr;
            } else {
                src_rate = kOutRate;
            }
            if (SUCCEEDED(cur_mt->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &ch)) && ch > 0) {
                src_ch = ch;
            } else {
                src_ch = kOutCh;
            }
            if (SUCCEEDED(cur_mt->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bps)) && bps > 0) {
                src_bits = bps;
            } else {
                src_bits = 16u;
            }
            cur_mt->Release();
        }

        active_path = path;
        active_is_temp = is_temp;
        active_repeat = repeat;
        return true;
    };

    auto decode_more = [&]() -> bool {
        if (!reader) return false;
        DWORD flags = 0;
        IMFSample* sample = nullptr;
        HRESULT hr = reader->ReadSample(
            static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM),
            0, nullptr, &flags, nullptr, &sample);
        if (FAILED(hr)) {
            if (sample) sample->Release();
            close_reader();
            track_ended_.store(true);
            return false;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (sample) sample->Release();
            if (active_repeat) {
                static constexpr GUID kGuidNull{};
                PROPVARIANT pv;
                PropVariantInit(&pv);
                pv.vt = VT_I8;
                pv.hVal.QuadPart = 0;
                reader->SetCurrentPosition(kGuidNull, pv);
                PropVariantClear(&pv);
                return true;
            }
            close_reader();
            track_ended_.store(true);
            return false;
        }
        if (!sample) return true;

        IMFMediaBuffer* buf = nullptr;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
            BYTE* ptr = nullptr;
            DWORD len = 0;
            if (SUCCEEDED(buf->Lock(&ptr, nullptr, &len)) && ptr && len > 0) {
                if (src_bits == 16u) {
                    const int16_t* s = reinterpret_cast<const int16_t*>(ptr);
                    size_t frames = len / (sizeof(int16_t) * src_ch);
                    for (size_t i = 0; i < frames; ++i) {
                        int16_t l = s[i * src_ch];
                        int16_t r = (src_ch >= 2u) ? s[i * src_ch + 1] : l;
                        pcm_q.push_back(l);
                        pcm_q.push_back(r);
                    }
                } else if (src_bits == 8u) {
                    size_t frames = len / src_ch;
                    for (size_t i = 0; i < frames; ++i) {
                        int16_t l = static_cast<int16_t>((static_cast<int>(ptr[i * src_ch]) - 128) << 8);
                        int16_t r = (src_ch >= 2u)
                            ? static_cast<int16_t>((static_cast<int>(ptr[i * src_ch + 1]) - 128) << 8)
                            : l;
                        pcm_q.push_back(l);
                        pcm_q.push_back(r);
                    }
                }
                buf->Unlock();
            }
            buf->Release();
        }
        sample->Release();
        return true;
    };

    while (!thread_stop_.load()) {
        WaitForSingleObject(evt, 20);
        if (thread_stop_.load()) break;

        bool paused = false;
        {
            std::lock_guard<std::mutex> lk(audio_mtx_);
            if (cmd_gen_ != last_cmd_gen) {
                last_cmd_gen = cmd_gen_;
                if (pending_stop_) {
                    close_reader();
                    pending_stop_ = false;
                } else if (!pending_path_.empty()) {
                    std::wstring p = std::move(pending_path_);
                    bool is_tmp = pending_is_temp_;
                    bool rep = pending_repeat_;
                    pending_path_.clear();
                    if (!open_reader(p, is_tmp, rep)) {
                        if (is_tmp) {
                            std::error_code ec;
                            fs::remove(p, ec);
                        }
                        track_ended_.store(true);
                    }
                }
            }
            if (pending_seek_ms_ >= 0 && reader) {
                static constexpr GUID kGuidNull{};
                PROPVARIANT pv;
                PropVariantInit(&pv);
                pv.vt = VT_I8;
                pv.hVal.QuadPart = pending_seek_ms_ * 10000LL;
                reader->SetCurrentPosition(kGuidNull, pv);
                PropVariantClear(&pv);
                pcm_q.clear();
                resample_pos = 0.0;
                pending_seek_ms_ = -1;
            }
            paused = audio_paused_;
        }

        for (size_t i = 0; i < kNumBufs; ++i) {
            if (!(hdrs[i].dwFlags & WHDR_DONE)) {
                continue;
            }
            std::fill(bufs[i].begin(), bufs[i].end(), 0);
            if (reader && !paused) {
                if (src_rate == kOutRate) {
                    while (pcm_q.size() < kSamplesPerBuf && reader) {
                        if (!decode_more()) break;
                    }
                    size_t avail = std::min(kSamplesPerBuf, pcm_q.size());
                    for (size_t j = 0; j < avail; ++j) {
                        bufs[i][j] = pcm_q.front();
                        pcm_q.pop_front();
                    }
                } else {
                    double step = static_cast<double>(src_rate) / static_cast<double>(kOutRate);
                    for (size_t f = 0; f < kFramesPerBuf; ++f) {
                        size_t idx = static_cast<size_t>(resample_pos);
                        while (pcm_q.size() < (idx + 2u) * 2u && reader) {
                            if (!decode_more()) break;
                        }
                        if (pcm_q.size() < (idx + 1u) * 2u) {
                            break;
                        }
                        double frac = resample_pos - static_cast<double>(idx);
                        int16_t l0 = pcm_q[idx * 2u];
                        int16_t r0 = pcm_q[idx * 2u + 1u];
                        int16_t l1 = (pcm_q.size() >= (idx + 2u) * 2u) ? pcm_q[(idx + 1u) * 2u] : l0;
                        int16_t r1 = (pcm_q.size() >= (idx + 2u) * 2u) ? pcm_q[(idx + 1u) * 2u + 1u] : r0;
                        bufs[i][f * 2u] = static_cast<int16_t>(l0 + (l1 - l0) * frac);
                        bufs[i][f * 2u + 1u] = static_cast<int16_t>(r0 + (r1 - r0) * frac);
                        resample_pos += step;
                    }
                    size_t consumed_frames = static_cast<size_t>(resample_pos);
                    size_t drop = std::min(consumed_frames * 2u, pcm_q.size());
                    for (size_t d = 0; d < drop; ++d) {
                        pcm_q.pop_front();
                    }
                    resample_pos -= static_cast<double>(drop / 2u);
                }
            }
            waveOutWrite(hwo, &hdrs[i], sizeof(WAVEHDR));
        }
    }

    close_reader();
    waveOutReset(hwo);
    for (size_t i = 0; i < kNumBufs; ++i) {
        waveOutUnprepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(hwo);
    if (evt) CloseHandle(evt);
    if (mf_init) MFShutdown();
    if (com_init) CoUninitialize();
}
