#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#include "audio_hle.hpp"
#include "arm_cpu.hpp"
#include "memory.hpp"
#include "vfs_hle.hpp"

#include <algorithm>
#include <cstdio>
#include <cwchar>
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

} // namespace

AudioHle::~AudioHle() {
    stop();
}

void AudioHle::stop() {
    stop_record();
    if (playing_) {
        mciSendStringW(L"stop ne260_snd", nullptr, 0, nullptr);
        mciSendStringW(L"close ne260_snd", nullptr, 0, nullptr);
        playing_ = false;
    }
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
        current_temp_path_ = tmp_file.wstring();

        std::wstring open_cmd = (std::wcscmp(ext, L".mp3") == 0)
            ? (L"open \"" + current_temp_path_ + L"\" type mpegvideo alias ne260_snd")
            : (L"open \"" + current_temp_path_ + L"\" alias ne260_snd");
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
                std::wstring open_cmd = L"open \"" + vfs.last_opened_avi_path() +
                                        L"\" type mpegvideo alias ne260_snd";
                if (mciSendStringW(open_cmd.c_str(), nullptr, 0, nullptr) == 0) {
                    mciSendStringW(L"set ne260_snd time format milliseconds", nullptr, 0, nullptr);
                    mciSendStringW(L"set ne260_snd video off", nullptr, 0, nullptr);
                    if (mciSendStringW(L"play ne260_snd", nullptr, 0, nullptr) == 0) {
                        playing_ = true;
                        last_poll_ms_ = GetTickCount64();
                    } else {
                        mciSendStringW(L"close ne260_snd", nullptr, 0, nullptr);
                    }
                }
            }
            c.mem().write8(0x3032f0dcu, 1u, c.pc());
            c.mem().write8(0x3032f0e4u, media_type, c.pc());
            c.mem().write8(0x3032f0e5u, 1u, c.pc());
            c.mem().write8(0x3032f0e3u, 0u, c.pc());
            c.mem().write32(0x3032f0f4u, 0u, c.pc());
            c.mem().write32(0x3032f0f8u, 0u, c.pc());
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
        if (!active) {
            if (from_fcmp3) {
                c.mem().write8(0x30328b54u, 1u, c.pc());
            } else {
                c.mem().write8(0x30328b58u, 1u, c.pc());
            }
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

        std::vector<uint8_t> data;
        vfs.read_bytes_from_fd(fd, file_len, data);
        play_bytes(data, repeat, media_type, "PlayFromFile");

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
        if (!active) {
            c.mem().write8(0x30328b58u, 1u, c.pc());
        }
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
        uint32_t ret = (enabled_ && (playing_ || video_streaming_))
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
            if (playing_) {
                mciSendStringW(L"pause ne260_snd", nullptr, 0, nullptr);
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
            if (playing_) {
                mciSendStringW(L"resume ne260_snd", nullptr, 0, nullptr);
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
}

void AudioHle::poll(MemoryBus& mem) {
    if (!enabled_ || !playing_) {
        return;
    }
    uint64_t now = GetTickCount64();
    if (now - last_poll_ms_ < 100ull) {
        return;
    }
    last_poll_ms_ = now;

    wchar_t mode_buf[64]{};
    MCIERROR err = mciSendStringW(L"status ne260_snd mode", mode_buf, 64, nullptr);
    if (err != 0 || std::wcsstr(mode_buf, L"stopped") != nullptr) {
        if (video_streaming_) {
            mciSendStringW(L"stop ne260_snd", nullptr, 0, nullptr);
            mciSendStringW(L"close ne260_snd", nullptr, 0, nullptr);
            playing_ = false;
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
        wchar_t cmd[128]{};
        if (video_paused_) {
            std::swprintf(cmd, 128, L"seek ne260_snd to %u", ms);
        } else {
            std::swprintf(cmd, 128, L"play ne260_snd from %u", ms);
        }
        mciSendStringW(cmd, nullptr, 0, nullptr);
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
