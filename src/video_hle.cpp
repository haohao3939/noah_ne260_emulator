#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <propvarutil.h>

#include "video_hle.hpp"
#include "arm_cpu.hpp"
#include "audio_hle.hpp"
#include "display.hpp"
#include "memory.hpp"
#include "vfs_hle.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

VideoHle::VideoHle() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    com_init_ = (hr == S_OK || hr == S_FALSE);
    if (SUCCEEDED(MFStartup(MF_VERSION))) {
        mf_init_ = true;
    }
}

VideoHle::~VideoHle() {
    close();
    if (mf_init_) {
        MFShutdown();
        mf_init_ = false;
    }
    if (com_init_) {
        CoUninitialize();
        com_init_ = false;
    }
}

void VideoHle::close() {
    if (reader_) {
        std::printf("[VIDEO] Close (%ls)\n", opened_path_.c_str());
        reader_->Release();
        reader_ = nullptr;
    }
    opened_path_.clear();
    src_w_ = 0;
    src_h_ = 0;
    stride_ = 0;
    last_ts_ms_ = 0;
    eof_ = false;
    frame_bgra_.clear();
}

void VideoHle::seek_ms(uint32_t ms) {
    if (!reader_) return;
    static constexpr GUID kGuidNull{};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    pv.vt = VT_I8;
    pv.hVal.QuadPart = static_cast<LONGLONG>(ms) * 10000LL;
    reader_->SetCurrentPosition(kGuidNull, pv);
    PropVariantClear(&pv);
    last_ts_ms_ = ms;
    eof_ = false;
}

bool VideoHle::decode_frame_to_fb(MemoryBus& mem, LcdDisplay& display,
                                    const std::wstring& avi_path, uint32_t pts_ms,
                                    int dst_x, int dst_y, int dst_w, int dst_h, uint32_t pc) {
    if (!mf_init_ || avi_path.empty()) {
        return false;
    }

    if (!reader_ || opened_path_ != avi_path) {
        close();

        IMFAttributes* attrs = nullptr;
        if (SUCCEEDED(MFCreateAttributes(&attrs, 1)) && attrs) {
            attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        }
        HRESULT hr = MFCreateSourceReaderFromURL(avi_path.c_str(), attrs, &reader_);
        if (attrs) attrs->Release();
        if (FAILED(hr) || !reader_) {
            std::printf("[VIDEO WARN] MFCreateSourceReaderFromURL failed hr=0x%08lx\n",
                        static_cast<unsigned long>(hr));
            close();
            return false;
        }

        IMFMediaType* mt = nullptr;
        hr = MFCreateMediaType(&mt);
        if (SUCCEEDED(hr) && mt) {
            mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
            hr = reader_->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, mt);
            mt->Release();
        }
        if (FAILED(hr)) {
            std::printf("[VIDEO WARN] SetCurrentMediaType(RGB32) failed hr=0x%08lx\n",
                        static_cast<unsigned long>(hr));
            close();
            return false;
        }

        IMFMediaType* cur_mt = nullptr;
        if (SUCCEEDED(reader_->GetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &cur_mt)) && cur_mt) {
            UINT32 w = 0, h = 0;
            if (SUCCEEDED(MFGetAttributeSize(cur_mt, MF_MT_FRAME_SIZE, &w, &h))) {
                src_w_ = w;
                src_h_ = h;
            }
            UINT32 u_stride = 0;
            if (SUCCEEDED(cur_mt->GetUINT32(MF_MT_DEFAULT_STRIDE, &u_stride))) {
                stride_ = static_cast<int32_t>(u_stride);
            } else {
                stride_ = static_cast<int32_t>(src_w_ * 4u);
            }
            cur_mt->Release();
        }
        if (src_w_ == 0 || src_h_ == 0) {
            src_w_ = 320;
            src_h_ = 240;
            stride_ = 320 * 4;
        }
        opened_path_ = avi_path;
        last_ts_ms_ = 0;
        eof_ = false;
        std::printf("[VIDEO] Opened %ls (%ux%u, stride=%d)\n",
                    avi_path.c_str(), src_w_, src_h_, stride_);
    }

    if (pts_ms + 300u < last_ts_ms_ || pts_ms > last_ts_ms_ + 2000u) {
        seek_ms(pts_ms);
    }

    if (!eof_ && (frame_bgra_.empty() || last_ts_ms_ < pts_ms)) {
        for (int iter = 0; iter < 48; ++iter) {
            DWORD stream_idx = 0, flags = 0;
            LONGLONG ts = 0;
            IMFSample* sample = nullptr;
            HRESULT hr = reader_->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM),
                0, &stream_idx, &flags, &ts, &sample);
            if (FAILED(hr)) {
                if (sample) sample->Release();
                break;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (!eof_) std::printf("[VIDEO] EOF at pts=%u ms\n", pts_ms);
                eof_ = true;
                if (sample) sample->Release();
                break;
            }
            uint32_t sample_ts_ms = (ts > 0) ? static_cast<uint32_t>(ts / 10000LL) : 0u;
            if (sample) {
                IMFMediaBuffer* buf = nullptr;
                if (SUCCEEDED(sample->ConvertToContiguousBuffer(&buf)) && buf) {
                    BYTE* p = nullptr;
                    DWORD max_len = 0, cur_len = 0;
                    if (SUCCEEDED(buf->Lock(&p, &max_len, &cur_len)) && p) {
                        uint32_t abs_stride = static_cast<uint32_t>(stride_ < 0 ? -stride_ : stride_);
                        if (abs_stride < src_w_ * 4u) abs_stride = src_w_ * 4u;
                        if (cur_len >= abs_stride * src_h_) {
                            frame_bgra_.resize(static_cast<size_t>(src_w_) * src_h_ * 4u);
                            for (uint32_t y = 0; y < src_h_; ++y) {
                                uint32_t src_y = (stride_ < 0) ? (src_h_ - 1u - y) : y;
                                std::memcpy(frame_bgra_.data() + static_cast<size_t>(y) * src_w_ * 4u,
                                            p + static_cast<size_t>(src_y) * abs_stride,
                                            static_cast<size_t>(src_w_) * 4u);
                            }
                            last_ts_ms_ = sample_ts_ms;
                        }
                        buf->Unlock();
                    }
                    buf->Release();
                }
                sample->Release();
                if (sample_ts_ms >= pts_ms) {
                    break;
                }
            }
        }
    }

    if (frame_bgra_.empty() || src_w_ == 0 || src_h_ == 0) {
        return false;
    }

    if (dst_w <= 0 || dst_h <= 0) {
        dst_x = 0;
        dst_y = 0;
        dst_w = static_cast<int>(LcdDisplay::WIDTH);
        dst_h = static_cast<int>(LcdDisplay::HEIGHT);
    }

    int x0 = std::max(0, dst_x);
    int y0 = std::max(0, dst_y);
    int x1 = std::min<int>(LcdDisplay::WIDTH, dst_x + dst_w);
    int y1 = std::min<int>(LcdDisplay::HEIGHT, dst_y + dst_h);
    if (x1 <= x0 || y1 <= y0) {
        return false;
    }

    uint32_t fb_va = mem.read32(0x30cf8980u, pc);
    if (fb_va == 0) {
        fb_va = display.fb_base();
    }
    if (fb_va == 0) {
        return false;
    }

    for (int y = y0; y < y1; ++y) {
        uint32_t sy = static_cast<uint32_t>(y - dst_y) * src_h_ / static_cast<uint32_t>(dst_h);
        if (sy >= src_h_) sy = src_h_ - 1u;
        const uint8_t* src_row = frame_bgra_.data() + static_cast<size_t>(sy) * src_w_ * 4u;
        uint32_t row_va = fb_va + static_cast<uint32_t>(y) * LcdDisplay::WIDTH * 2u;
        for (int x = x0; x < x1; ++x) {
            uint32_t sx = static_cast<uint32_t>(x - dst_x) * src_w_ / static_cast<uint32_t>(dst_w);
            if (sx >= src_w_) sx = src_w_ - 1u;
            const uint8_t* px = src_row + static_cast<size_t>(sx) * 4u;
            uint16_t rgb565 = static_cast<uint16_t>(((px[2] >> 3) << 11) |
                                                    ((px[1] >> 2) << 5) |
                                                    (px[0] >> 3));
            mem.write16(row_va + static_cast<uint32_t>(x) * 2u, rgb565, pc);
        }
    }

    display.update_from_rgb565(mem, fb_va, LcdDisplay::WIDTH, LcdDisplay::HEIGHT, pc);
    return true;
}

void VideoHle::install(ArmCpu& cpu, VfsHle& vfs, AudioHle& audio, LcdDisplay& display) {
    auto yuv_hook = [this, &vfs, &audio, &display](ArmCpu& c) -> bool {
        uint32_t sp = c.reg(13);
        int dst_x = static_cast<int16_t>(c.mem().read32(sp + 4u, c.pc()) & 0xFFFFu);
        int dst_y = static_cast<int16_t>(c.mem().read32(sp + 8u, c.pc()) & 0xFFFFu);
        int dst_w = static_cast<int16_t>(c.mem().read32(sp + 12u, c.pc()) & 0xFFFFu);
        int dst_h = static_cast<int16_t>(c.mem().read32(sp + 16u, c.pc()) & 0xFFFFu);

        uint32_t p_playback = c.mem().read32(0x3032c144u, c.pc());
        uint32_t pts_ms = (p_playback != 0) ? c.mem().read32(p_playback + 0x2cu, c.pc()) : 0u;
        if (pts_ms == 0u && audio.is_video_streaming()) {
            pts_ms = audio.current_time_ms();
        }

        decode_frame_to_fb(c.mem(), display, vfs.last_opened_avi_path(),
                           pts_ms, dst_x, dst_y, dst_w, dst_h, c.pc());
        c.return_from_call();
        return true;
    };

    cpu.add_hook(0x3004e8f0u, yuv_hook);
    cpu.add_hook(0x3004e87cu, yuv_hook);

    cpu.add_hook(0x3020ad30u, [this](ArmCpu&) -> bool {
        close();
        return false;
    });

    cpu.add_hook(0x3020b28cu, [this, &audio](ArmCpu& c) -> bool {
        uint32_t ms = c.reg(0);
        audio.seek_video_ms(ms);
        seek_ms(ms);
        return false;
    });
}
