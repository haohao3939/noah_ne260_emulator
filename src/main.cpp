#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>

#include "arm_cpu.hpp"
#include "audio_hle.hpp"
#include "display.hpp"
#include "fast_hle.hpp"
#include "logger.hpp"
#include "memory.hpp"
#include "mmio.hpp"
#include "vfs_hle.hpp"
#include "video_hle.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

static void ensure_workspace_cwd() {
    namespace fs = std::filesystem;
    std::error_code ec;
    if (fs::exists(L"extracted\\A\\spring.bin", ec)) {
        return;
    }
    wchar_t exe_buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        fs::path exe_dir = fs::path(exe_buf).parent_path();
        if (fs::exists(exe_dir / L"extracted\\A\\spring.bin", ec)) {
            SetCurrentDirectoryW(exe_dir.c_str());
        } else if (fs::exists(exe_dir.parent_path() / L"extracted\\A\\spring.bin", ec)) {
            SetCurrentDirectoryW(exe_dir.parent_path().c_str());
        }
    }
}

static std::wstring utf8_to_wide(const char* s) {
    if (!s || !*s) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
        if (n <= 0) return L"";
        std::wstring w(n - 1, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
        return w;
    }
    std::wstring w(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, -1, w.data(), n);
    return w;
}

int main(int argc, char* argv[]) {
    std::wstring bin_path = L"extracted\\A\\spring.bin";
    uint64_t max_steps = 0;
    bool max_steps_set = false;
    bool trace_mmio = false;
    uint64_t trace_pc_count = 0;
    uint64_t timer_irq_interval = 10000;
    bool dump_regs = false;
    bool fast_delay = true;
    uint32_t chip_id = 0x2020200Au;
    bool trace_fs = false;
    bool headless = false;
    bool boot_anim_test = false;
    int scale = 2;
    double cpu_mips = 0.0;
    std::string dump_fb_path;
    std::string dump_first_fb_path;
    std::wstring drive_a, drive_b, drive_c;
    std::wstring log_path;
    bool enable_log = true;
    bool has_inject_touch = false;
    int32_t inject_tx = 0, inject_ty = 0;
    bool has_inject_board = false;
    int32_t inject_bx = 0, inject_by = 0;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--bin" && i + 1 < argc) {
            bin_path = utf8_to_wide(argv[++i]);
        } else if (arg == "--max-steps" && i + 1 < argc) {
            max_steps = std::strtoull(argv[++i], nullptr, 0);
            max_steps_set = true;
        } else if (arg == "--trace-mmio") {
            trace_mmio = true;
        } else if (arg == "--trace-fs") {
            trace_fs = true;
        } else if (arg == "--headless") {
            headless = true;
        } else if (arg == "--boot-anim") {
            boot_anim_test = true;
        } else if (arg == "--scale" && i + 1 < argc) {
            scale = std::atoi(argv[++i]);
        } else if (arg == "--mips" && i + 1 < argc) {
            cpu_mips = std::strtod(argv[++i], nullptr);
        } else if (arg == "--dump-fb" && i + 1 < argc) {
            dump_fb_path = argv[++i];
        } else if (arg == "--dump-first-fb" && i + 1 < argc) {
            dump_first_fb_path = argv[++i];
        } else if (arg == "--inject-touch" && i + 1 < argc) {
            std::sscanf(argv[++i], "%d,%d", &inject_tx, &inject_ty);
            has_inject_touch = true;
        } else if (arg == "--inject-board" && i + 1 < argc) {
            std::sscanf(argv[++i], "%d,%d", &inject_bx, &inject_by);
            has_inject_board = true;
        } else if (arg == "--drive-a" && i + 1 < argc) {
            drive_a = utf8_to_wide(argv[++i]);
        } else if (arg == "--drive-b" && i + 1 < argc) {
            drive_b = utf8_to_wide(argv[++i]);
        } else if (arg == "--drive-c" && i + 1 < argc) {
            drive_c = utf8_to_wide(argv[++i]);
        } else if (arg == "--trace-pc" && i + 1 < argc) {
            trace_pc_count = std::strtoull(argv[++i], nullptr, 0);
        } else if (arg == "--timer-irq" && i + 1 < argc) {
            timer_irq_interval = std::strtoull(argv[++i], nullptr, 0);
        } else if (arg == "--dump-regs") {
            dump_regs = true;
        } else if (arg == "--no-fast-delay") {
            fast_delay = false;
        } else if (arg == "--chip-id" && i + 1 < argc) {
            chip_id = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 16));
        } else if (arg == "--log" && i + 1 < argc) {
            log_path = utf8_to_wide(argv[++i]);
        } else if (arg == "--no-log") {
            enable_log = false;
        } else if (arg == "--help" || arg == "-h") {
            std::printf("Usage: ne260_emu [options]\n"
                        "  --bin <path>            Firmware binary (default: extracted\\A\\spring.bin)\n"
                        "  --max-steps <N>         Max instructions (default: unlimited in GUI, 30000000 in headless)\n"
                        "  --headless              Run without opening Win32 window\n"
                        "  --scale <N>             Window scale factor (default: 2 -> 640x480)\n"
                        "  --mips <N>              GUI CPU speed limit in MIPS (default: 0=unlimited)\n"
                        "  --dump-fb <path.bmp>    Save final LCD framebuffer to BMP on exit\n"
                        "  --dump-first-fb <bmp>   Save first non-black LCD frame to BMP\n"
                        "  --trace-mmio            Log first 8 reads/writes of each MMIO register\n"
                        "  --trace-fs              Log verbose VFS reads/seeks/lengths\n"
                        "  --drive-a/b/c <dir>     Override host directories for A:/, B:/, C:/\n"
                        "  --trace-pc <N>          Log first N executed PCs\n"
                        "  --timer-irq <N>         Trigger System Timer IRQ every N steps (default: 10000, 0=off)\n"
                        "  --no-fast-delay         Do not skip busy-wait delay loops\n"
                        "  --chip-id <hex>         BootROM chip ID at 0x00003934 (default: 2020200A)\n"
                        "  --dump-regs             Dump CPU registers on exit\n");
            return 0;
        }
    }

    if (headless && !max_steps_set) {
        max_steps = 30000000;
    }

    ensure_workspace_cwd();
    if (enable_log) {
        if (log_path.empty()) {
            log_path = Logger::default_log_path();
        }
        Logger::init(log_path);
        Logger::install_crash_handlers();
        wchar_t cwd_buf[MAX_PATH]{};
        GetCurrentDirectoryW(MAX_PATH, cwd_buf);
        std::printf("[LOG] File=%ls CWD=%ls\n", log_path.c_str(), cwd_buf);
    }

    MmioBus mmio;
    mmio.set_trace(trace_mmio);
    mmio.set_poll_detect(headless);
    std::string uart_line;
    mmio.set_uart_capture([&](uint8_t ch) {
        if (ch == '\r') return;
        if (ch == '\n') {
            std::printf("[UART] %s\n", uart_line.c_str());
            uart_line.clear();
        } else {
            uart_line.push_back(static_cast<char>(ch));
        }
    });

    LARGE_INTEGER qpc_freq{};
    QueryPerformanceFrequency(&qpc_freq);

    // 0x20090114: Anyka 30-bit hardware timer (bit 31 = enable, bit 30 = overflow flag)
    MemoryBus* mem_ptr = nullptr;
    uint32_t hw_timer_val = 0;
    int64_t hw_timer_last_qpc = 0;
    double hw_timer_frac_ticks = 0.0;
    mmio.register_read(0x20090114u, [&](uint32_t, uint32_t) -> uint32_t {
        if (hw_timer_val & 0x80000000u) {
            uint32_t cnt = hw_timer_val & 0x3FFFFFFFu;
            uint32_t dec_ticks = 16384u;
            if (!headless) {
                LARGE_INTEGER now{};
                QueryPerformanceCounter(&now);
                if (hw_timer_last_qpc == 0) {
                    hw_timer_last_qpc = now.QuadPart;
                    dec_ticks = 0u;
                } else {
                    uint32_t tpm = mem_ptr ? mem_ptr->read32(0x30d1f8f8u, 0u) : 0u;
                    double freq_hz = (tpm >= 1000u && tpm <= 300000u)
                        ? (static_cast<double>(tpm) * 1000.0)
                        : 84000000.0;
                    double elapsed = static_cast<double>(now.QuadPart - hw_timer_last_qpc) * freq_hz /
                        static_cast<double>(qpc_freq.QuadPart) + hw_timer_frac_ticks;
                    hw_timer_last_qpc = now.QuadPart;
                    uint64_t ticks = static_cast<uint64_t>(elapsed);
                    hw_timer_frac_ticks = elapsed - static_cast<double>(ticks);
                    if (ticks >= 0x40000000ull) {
                        hw_timer_val |= 0x40000000u;
                    }
                    dec_ticks = static_cast<uint32_t>(ticks & 0x3FFFFFFFu);
                }
            }
            if (dec_ticks > 0) {
                if (cnt >= dec_ticks) {
                    cnt -= dec_ticks;
                } else {
                    cnt = (cnt + 0x40000000u) - dec_ticks;
                    hw_timer_val |= 0x40000000u;
                }
                hw_timer_val = (hw_timer_val & 0xC0000000u) | cnt;
            }
        }
        return hw_timer_val;
    });
    mmio.register_write(0x20090114u, [&](uint32_t, uint32_t val, uint32_t) {
        hw_timer_val = val;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        hw_timer_last_qpc = now.QuadPart;
        hw_timer_frac_ticks = 0.0;
    });

    // 0x20090014 (Timer 1 -> IRQ Bit 17, e.g. 0x8501BD00 = 1000 ms @ 84 MHz)
    // 0x20090018 (Timer 2 -> IRQ Bit 16, e.g. 0x800668A0 = 5 ms @ 84 MHz)
    double timer1_period_sec = 1.0;
    bool timer1_enabled = false;
    double timer2_period_sec = 0.005;
    bool timer2_enabled = false;
    mmio.register_write(0x20090014u, [&](uint32_t, uint32_t val, uint32_t) {
        timer1_enabled = (val & 0x80000000u) != 0;
        uint32_t reload = val & 0x3FFFFFFFu;
        if (reload > 0) {
            timer1_period_sec = std::clamp(static_cast<double>(reload) / 84000000.0, 0.005, 5.0);
        }
    });
    mmio.register_write(0x20090018u, [&](uint32_t, uint32_t val, uint32_t) {
        timer2_enabled = (val & 0x80000000u) != 0;
        uint32_t reload = val & 0x3FFFFFFFu;
        if (reload > 0) {
            timer2_period_sec = std::clamp(static_cast<double>(reload) / 84000000.0, 0.002, 1.0);
        }
    });

    MemoryBus mem(mmio);
    mem_ptr = &mem;
    if (!mem.load_binary(bin_path, MemoryBus::SDRAM_BASE, true)) {
        if (!headless) {
            MessageBoxW(nullptr, L"Cannot find extracted\\A\\spring.bin.\nPlease run from the workspace root or emu\\ folder.", L"Noah NE260 Emulator", MB_OK | MB_ICONERROR);
        }
        return 1;
    }

    LcdDisplay display;
    if (!headless) {
        if (!display.init_window(scale)) {
            std::fprintf(stderr, "[ERR] Failed to create Win32 LCD window.\n");
            MessageBoxW(nullptr, L"Failed to create Win32 LCD window.", L"Noah NE260 Emulator", MB_OK | MB_ICONERROR);
            return 1;
        }
        display.pump_events();
    }

    uint32_t lcd_w = 320;
    uint32_t lcd_h = 240;
    uint32_t lcd_fb_addr = 0;
    bool saved_first_fb = false;

    mmio.register_write(0x20010008u, [&](uint32_t, uint32_t val, uint32_t) {
        uint32_t w = val & 0xFFFu;
        uint32_t h = (val >> 12) & 0xFFFu;
        if (w > 0 && h > 0) {
            lcd_w = w;
            lcd_h = h;
        }
    });
    mmio.register_write(0x20010014u, [&](uint32_t, uint32_t val, uint32_t) {
        lcd_fb_addr = val;
    });
    mmio.register_read(0x20010058u, [](uint32_t, uint32_t) -> uint32_t {
        return 0x00000008u; // LCD refresh complete
    });
    mmio.register_read(0x200d0010u, [](uint32_t, uint32_t) -> uint32_t {
        return 0x00000010u; // RTC ready ((val & 0x410) == 0x10)
    });
    mmio.register_read(0x20000040u, [](uint32_t, uint32_t) -> uint32_t {
        return 0x000003FFu; // Full 10-bit SAR Battery ADC reading
    });
    mmio.register_read(0x2009000cu, [](uint32_t, uint32_t) -> uint32_t {
        // Keypad matrix row pins {0, 1, 6, 17} pull-up HIGH (unpressed), plus GPIO 23 HIGH (speaker/power OK)
        return (1u << 0) | (1u << 1) | (1u << 6) | (1u << 17) | (1u << 23);
    });
    mmio.register_write(0x20010054u, [&](uint32_t, uint32_t val, uint32_t pc) {
        if ((val & 4u) != 0 && lcd_fb_addr != 0) {
            display.update_from_rgb565(mem, lcd_fb_addr, lcd_w, lcd_h, pc);
            if (display.frame_count() <= 10 || (display.frame_count() % 20) == 0) {
                std::printf("[LCD] Frame #%llu: fb=0x%08x (%ux%u) non_black=%u\n",
                            static_cast<unsigned long long>(display.frame_count()),
                            lcd_fb_addr, lcd_w, lcd_h, display.last_non_black_pixels());
            }
            if (!saved_first_fb && !dump_first_fb_path.empty() && display.last_non_black_pixels() > 0) {
                display.save_bmp(dump_first_fb_path);
                saved_first_fb = true;
                std::printf("[LCD] Saved first non-black frame to %s\n", dump_first_fb_path.c_str());
            }
        }
    });

    ArmCpu cpu(mem);
    cpu.reset(MemoryBus::SDRAM_BASE);
    Logger::register_cpu(&cpu);
    mem.phys_write32_checked(0x00003934u, chip_id);

    // Trap NULL call at 0x00000000; redirect SWI (0x08) and IRQ (0x18) to SDRAM vectors
    bool null_call_hit = false;
    cpu.add_hook(0x00000000u, [&](ArmCpu& c) -> bool {
        if (c.steps() > 0) {
            std::printf("[NULL CALL] pc=0x00000000 from lr=0x%08x sp=0x%08x r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x\n",
                        c.reg(14), c.reg(13), c.reg(0), c.reg(1), c.reg(2), c.reg(3));
            null_call_hit = true;
            c.break_batch();
            return true;
        }
        return false;
    });
    cpu.add_hook(0x00000008u, [](ArmCpu& c) -> bool {
        c.set_reg(15, MemoryBus::SDRAM_BASE + 0x08u);
        return true;
    });
    cpu.add_hook(0x00000018u, [](ArmCpu& c) -> bool {
        c.set_reg(15, MemoryBus::SDRAM_BASE + 0x18u);
        return true;
    });

    bool gui_closed = false;
    uint64_t pace_base_step = 0;
    int64_t pace_base_qpc = 0;
    auto reset_pace = [&]() {
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        pace_base_step = cpu.steps();
        pace_base_qpc = now.QuadPart;
    };

    if (fast_delay) {
        auto skip_us_delay = [](ArmCpu& c) -> bool {
            c.return_from_call();
            return true;
        };
        cpu.add_hook(0x30049b8cu, skip_us_delay); // mini_delay (us)
        cpu.add_hook(0x3005daf0u, skip_us_delay); // hw us_delay (microseconds, NOT ms!)
        auto handle_delay_ms = [&](ArmCpu& c) -> bool {
            if (!headless && display.frame_count() >= 1) {
                uint32_t ms = std::min<uint32_t>(c.reg(0), 5000u);
                uint64_t end_ms = GetTickCount64() + ms;
                while (GetTickCount64() < end_ms) {
                    if (!display.pump_events()) {
                        gui_closed = true;
                        break;
                    }
                    uint64_t rem = end_ms - GetTickCount64();
                    if (rem == 0) break;
                    Sleep(static_cast<DWORD>(std::min<uint64_t>(rem, 10ull)));
                }
                reset_pace();
            }
            c.return_from_call();
            return true;
        };
        cpu.add_hook(0x30049bbcu, handle_delay_ms); // delay_ms
    }

    VfsHle vfs;
    if (!drive_a.empty()) vfs.set_drive_root('A', drive_a);
    if (!drive_b.empty()) vfs.set_drive_root('B', drive_b);
    if (!drive_c.empty()) vfs.set_drive_root('C', drive_c);
    vfs.set_trace(trace_fs);
    vfs.install(cpu);

    AudioHle audio;
    audio.set_enabled(!headless);
    audio.install(cpu, vfs);

    VideoHle video;
    video.install(cpu, vfs, audio, display);
    install_fast_hle(cpu);

    // Bypass resistive touch calibration blocking loop (0x3005e0c8 -> 0x3005e644 sets calibrated=1 & returns 1)
    cpu.add_hook(0x3005e0c8u, [](ArmCpu& c) -> bool {
        std::printf("[HLE] Bypassed resistive touch calibration -> calibrated=1\n");
        c.set_reg(15, 0x3005e644u);
        return true;
    });

    // Prevent batlowflag=1 low-battery shutdown at 0x30010fe8 -> jump to clean return-0 (0x3001103c)
    cpu.add_hook(0x30010fe8u, [](ArmCpu& c) -> bool {
        c.set_reg(15, 0x3001103cu);
        return true;
    });

    // Pretend external DC power is connected (0x300485d8 -> return 1):
    // cleanly disables AutoPowerOff (0x3001df88), ScreenSaver/BacklightOff (0x3001e1a4),
    // BatWarn (0x3001e360), and LowBatPowerOff (0x30035a20), even without AA batteries.
    cpu.add_hook(0x300485d8u, [](ArmCpu& c) -> bool {
        c.set_reg(0, 1u);
        c.return_from_call();
        return true;
    });

    // Input injection hook at 0x30065614 (VME_GetEvent entry, called by both VME_MainLoop and modal loops like NEPlayer)
    struct SavedRegs { uint32_t r0, r1, r2, r3, r12, lr; };
    SavedRegs saved_regs{};
    bool in_input_inject = false;
    bool boot_cartoon_deferred = false;
    bool boot_cartoon_stopping = false;
    bool in_boot_power_on = false;
    bool swallow_boot_skip_touch = false;
    SavedRegs saved_exit_regs{};
    bool in_exit_cleanup = false;
    const bool play_full_boot_anim = !headless || boot_anim_test;
    uint64_t inject_down_step = 0;
    int inject_stage = 0; // 0=waiting for frame>=5, 1=down sent, 2=up sent
    uint64_t inject_board_down_step = 0;
    int inject_board_stage = 0;
    int64_t next_t1_qpc = 0;
    int64_t next_t2_qpc = 0;
    uint32_t idle_vme_loops = 0;

    // Defer BootCartoon_Stop (0x30000f20) when called from initinit_power_on (lr=0x300032dc) so all 8 frames play
    cpu.add_hook(0x30000f20u, [&](ArmCpu& c) -> bool {
        if (c.reg(14) == 0x300032dcu) {
            in_boot_power_on = true;
        }
        if (play_full_boot_anim && !boot_cartoon_stopping && c.reg(14) == 0x300032dcu) {
            uint8_t active = c.mem().read8(0x30d96ff2u, c.pc());
            uint8_t count = c.mem().read8(0x30d96ff1u, c.pc());
            if (active != 0 && count < 8u) {
                boot_cartoon_deferred = true;
                std::printf("[BOOT] Deferring BootCartoon_Stop at frame %u/8 to play full boot animation\n", count);
                c.return_from_call();
                return true;
            }
        }
        return false;
    });

    // Keep init_power_on active until all 8 boot cartoon frames finish drawing
    cpu.add_hook(0x3000372cu, [&](ArmCpu& c) -> bool {
        if (boot_cartoon_deferred) {
            uint8_t active = c.mem().read8(0x30d96ff2u, c.pc());
            uint8_t count = c.mem().read8(0x30d96ff1u, c.pc());
            if (active != 0 && count < 8u) {
                c.return_from_call();
                return true;
            }
        }
        return false;
    });

    // Safety-net at exitinit_power_on (0x3000331c): ensure BMPRESDATA.BIN & 350ms vtimer are freed before leaving
    cpu.add_hook(0x3000331cu, [&](ArmCpu& c) -> bool {
        if (in_exit_cleanup) {
            in_exit_cleanup = false;
            boot_cartoon_stopping = false;
            in_boot_power_on = false;
            c.set_reg(0, saved_exit_regs.r0);
            c.set_reg(1, saved_exit_regs.r1);
            c.set_reg(2, saved_exit_regs.r2);
            c.set_reg(3, saved_exit_regs.r3);
            c.set_reg(12, saved_exit_regs.r12);
            c.set_reg(14, saved_exit_regs.lr);
            return false;
        }
        if (boot_cartoon_deferred) {
            saved_exit_regs = {c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(12), c.reg(14)};
            in_exit_cleanup = true;
            boot_cartoon_deferred = false;
            boot_cartoon_stopping = true;
            c.set_reg(14, 0x3000331cu);
            c.set_reg(15, 0x30000f20u);
            return true;
        }
        in_boot_power_on = false;
        return false;
    });

    cpu.add_hook(0x30065614u, [&](ArmCpu& c) -> bool {
        if (in_input_inject) {
            in_input_inject = false;
            boot_cartoon_stopping = false;
            c.set_reg(0, saved_regs.r0);
            c.set_reg(1, saved_regs.r1);
            c.set_reg(2, saved_regs.r2);
            c.set_reg(3, saved_regs.r3);
            c.set_reg(12, saved_regs.r12);
            c.set_reg(14, saved_regs.lr);
            return false;
        }

        if (boot_cartoon_deferred) {
            uint8_t active = c.mem().read8(0x30d96ff2u, c.pc());
            uint8_t count = c.mem().read8(0x30d96ff1u, c.pc());
            uint8_t ready = c.mem().read8(0x30d96ff3u, c.pc());
            if (active == 0) {
                boot_cartoon_deferred = false;
            } else if (count < 8u && ready != 0) {
                saved_regs = {c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(12), c.reg(14)};
                in_input_inject = true;
                c.set_reg(14, 0x30065614u);
                c.set_reg(15, 0x30000fd4u); // BootCartoon_DrawNextFrame
                return true;
            } else if (count >= 8u) {
                boot_cartoon_deferred = false;
                boot_cartoon_stopping = true;
                saved_regs = {c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(12), c.reg(14)};
                in_input_inject = true;
                c.set_reg(14, 0x30065614u);
                c.set_reg(15, 0x30000f20u); // BootCartoon_Stop
                return true;
            }
        }

        if (has_inject_touch) {
            if (inject_stage == 0 && display.frame_count() >= 5) {
                if (inject_down_step == 0) {
                    inject_down_step = c.steps() + 500000;
                } else if (c.steps() >= inject_down_step) {
                    inject_stage = 1;
                    display.push_event({InputEvent::Kind::Touch, 1, inject_tx, inject_ty});
                }
            } else if (inject_stage == 1 && c.steps() >= inject_down_step + 500000) {
                inject_stage = 2;
                display.push_event({InputEvent::Kind::Touch, 0, inject_tx, inject_ty});
            }
        }
        if (has_inject_board) {
            if (inject_board_stage == 0 && display.frame_count() >= 5) {
                if (inject_board_down_step == 0) {
                    inject_board_down_step = c.steps() + 500000;
                } else if (c.steps() >= inject_board_down_step) {
                    inject_board_stage = 2;
                    display.push_event({InputEvent::Kind::Board, 1, inject_bx, inject_by});
                }
            }
        }

        InputEvent ev;
        if (!display.pop_event(ev)) {
            if (!headless && display.frame_count() >= 1) {
                ++idle_vme_loops;
                if (idle_vme_loops >= 8u) {
                    idle_vme_loops = 0;
                    if (!display.pump_events()) {
                        gui_closed = true;
                        c.break_batch();
                        return false;
                    }
                    LARGE_INTEGER now_qpc{};
                    QueryPerformanceCounter(&now_qpc);
                    int64_t one_ms_qpc = qpc_freq.QuadPart / 1000;
                    if (next_t2_qpc == 0 || (now_qpc.QuadPart + one_ms_qpc < next_t2_qpc &&
                                             now_qpc.QuadPart + one_ms_qpc < next_t1_qpc)) {
                        Sleep(1);
                        reset_pace();
                    }
                }
            }
            saved_regs = {c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(12), c.reg(14)};
            if (audio.dispatch_record_callback(c)) {
                in_input_inject = true;
                return true;
            }
            return false;
        }
        idle_vme_loops = 0;

        if (ev.kind == InputEvent::Kind::Touch) {
            if (swallow_boot_skip_touch) {
                if (ev.type == 2u) {
                    return false;
                }
                if (ev.type == 0u) {
                    swallow_boot_skip_touch = false;
                    return false;
                }
                swallow_boot_skip_touch = false;
            }
            if (ev.type == 1u && (boot_cartoon_deferred || in_boot_power_on)) {
                uint8_t count = c.mem().read8(0x30d96ff1u, c.pc());
                std::printf("[BOOT] Touch detected at frame %u/8 -> skipping boot animation\n", count);
                audio.stop();
                c.mem().write8(0x3032f0dcu, 0u, c.pc());
                c.mem().write8(0x3032f0e4u, 0u, c.pc());
                c.mem().write8(0x3032f0e5u, 0u, c.pc());
                c.mem().write8(0x3032f0e3u, 1u, c.pc());
                c.mem().write8(0x30328b54u, 1u, c.pc());
                swallow_boot_skip_touch = true;
                if (boot_cartoon_deferred) {
                    boot_cartoon_deferred = false;
                    boot_cartoon_stopping = true;
                    saved_regs = {c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(12), c.reg(14)};
                    in_input_inject = true;
                    c.set_reg(14, 0x30065614u);
                    c.set_reg(15, 0x30000f20u);
                    return true;
                }
                return false;
            }
        }

        saved_regs = {c.reg(0), c.reg(1), c.reg(2), c.reg(3), c.reg(12), c.reg(14)};
        in_input_inject = true;

        if (ev.kind == InputEvent::Kind::Touch) {
            uint32_t rot = c.mem().read32(0x30328258u, c.pc());
            int32_t px = ev.x;
            int32_t py = ev.y;
            if (rot == 2u) {
                px = ev.y;
                py = 320 - ev.x;
            } else if (rot == 3u) {
                px = 320 - ev.x;
                py = 240 - ev.y;
            } else if (rot == 0u) {
                px = 240 - ev.y;
                py = ev.x;
            }
            if (ev.type == 0u || ev.type == 1u) {
                std::printf("[INPUT] Touch type=%u screen=(%d,%d) raw=(%d,%d) rot=%u\n",
                            ev.type, ev.x, ev.y, px, py, rot);
            }
            c.set_reg(0, ev.type);
            c.set_reg(1, static_cast<uint32_t>(px));
            c.set_reg(2, static_cast<uint32_t>(py));
            c.set_reg(14, 0x30065614u);
            c.set_reg(15, 0x30003fbcu);
            return true;
        } else if (ev.kind == InputEvent::Kind::Board) {
            const char* side = (ev.x < LcdDisplay::BOARD_SPLIT_X) ? "left" : "right";
            std::printf("[INPUT] Board type=%u pos=(%d,%d) side=%s\n",
                        ev.type, ev.x, ev.y, side);
            c.mem().write16(0x30d96924u, static_cast<uint16_t>(ev.x), c.pc()); // gs + 0x84 (board X)
            c.mem().write16(0x30d96926u, static_cast<uint16_t>(ev.y), c.pc()); // gs + 0x86 (board Y)
            uint32_t struct_va = 0x0000f800u;
            uint32_t press_type = (ev.type == 2u) ? 2u : 0u; // 0 = short press, 2 = up
            c.mem().write32(struct_va + 0u, 16u, c.pc());     // keyID = 16 (kbUART)
            c.mem().write32(struct_va + 4u, press_type, c.pc());
            c.mem().write32(struct_va + 8u, ev.type, c.pc()); // 1 = down, 2 = up
            c.set_reg(0, struct_va);
            c.set_reg(14, 0x30065614u);
            c.set_reg(15, 0x30003b10u);
            return true;
        } else {
            uint32_t press_type = (ev.type == 2u) ? 2u : static_cast<uint32_t>(ev.y);
            std::printf("[INPUT] Key type=%u keyID=%d press=%u\n", ev.type, ev.x, press_type);
            uint32_t struct_va = 0x0000f800u; // unused low SRAM (clear of VfsHle::kScratchVa=0x0000f000)
            c.mem().write32(struct_va + 0u, static_cast<uint32_t>(ev.x), c.pc());
            c.mem().write32(struct_va + 4u, press_type, c.pc());
            c.mem().write32(struct_va + 8u, ev.type, c.pc());
            c.set_reg(0, struct_va);
            c.set_reg(14, 0x30065614u);
            c.set_reg(15, 0x30003b10u);
            return true;
        }
    });

    std::printf("Loaded firmware into 0x%08x. Mode=%s, max_steps=%llu\n",
                MemoryBus::SDRAM_BASE,
                headless ? "headless" : "GUI",
                static_cast<unsigned long long>(max_steps));

    if (!headless) {
        timeBeginPeriod(1);
    }

    bool prev_mmu = false;
    uint64_t timer_tick_idx = 0;
    for (uint64_t step = 0; max_steps == 0 || step < max_steps; ) {
        if (step < trace_pc_count) {
            std::printf("[TRACE] step=%llu pc=0x%08x\n",
                        static_cast<unsigned long long>(step), cpu.pc());
        }

        if (!headless && (step & 0xFFFu) == 0) {
            if (!display.pump_events()) {
                std::printf("[GUI] Window closed by user at step=%llu.\n",
                            static_cast<unsigned long long>(cpu.steps()));
                break;
            }
            audio.poll(mem);
            if ((step & 0x3FFFu) == 0 && cpu_mips > 0.0 && display.frame_count() >= 1) {
                if (pace_base_qpc == 0) {
                    reset_pace();
                } else {
                    LARGE_INTEGER now_qpc{};
                    QueryPerformanceCounter(&now_qpc);
                    double target_sec = static_cast<double>(cpu.steps() - pace_base_step) / (cpu_mips * 1e6);
                    double actual_sec = static_cast<double>(now_qpc.QuadPart - pace_base_qpc) / static_cast<double>(qpc_freq.QuadPart);
                    if (target_sec > actual_sec + 0.001) {
                        int max_wait = 50;
                        while (max_wait-- > 0) {
                            Sleep(1);
                            if (!display.pump_events()) {
                                gui_closed = true;
                                break;
                            }
                            QueryPerformanceCounter(&now_qpc);
                            actual_sec = static_cast<double>(now_qpc.QuadPart - pace_base_qpc) / static_cast<double>(qpc_freq.QuadPart);
                            if (actual_sec >= target_sec) break;
                        }
                        if (gui_closed) break;
                    } else if (actual_sec > target_sec + 0.050) {
                        reset_pace();
                    }
                }
            }
        }

        uint32_t ran = 0;
        if (step < trace_pc_count) {
            if (cpu.step()) ran = 1u;
        } else {
            uint64_t batch = 4096u;
            if (max_steps > 0) {
                batch = std::min<uint64_t>(batch, max_steps - step);
            }
            if (!headless) {
                batch = std::min<uint64_t>(batch, 4096u - (step & 0xFFFu));
            }
            if (timer_irq_interval > 0 && mem.mmu_enabled()) {
                if (headless || display.frame_count() < 1) {
                    batch = std::min<uint64_t>(batch, timer_irq_interval - (cpu.steps() % timer_irq_interval));
                } else {
                    batch = std::min<uint64_t>(batch, 1024u - (cpu.steps() & 0x3FFu));
                }
            }
            ran = cpu.run_steps(static_cast<uint32_t>(std::max<uint64_t>(1u, batch)));
        }
        step += ran;

        if (cpu.halted() || null_call_hit || gui_closed) {
            if (!null_call_hit && !gui_closed) {
                std::printf("[HALT] at step=%llu: %s\n",
                            static_cast<unsigned long long>(cpu.steps()),
                            cpu.halt_reason() ? cpu.halt_reason() : "unknown");
            } else if (gui_closed) {
                std::printf("[GUI] Window closed by user at step=%llu.\n",
                            static_cast<unsigned long long>(cpu.steps()));
            }
            break;
        }

        if (mem.mmu_enabled() != prev_mmu) {
            prev_mmu = mem.mmu_enabled();
            std::printf("[MMU] %s at step=%llu pc=0x%08x ttbr=0x%08x\n",
                        prev_mmu ? "ENABLED" : "DISABLED",
                        static_cast<unsigned long long>(cpu.steps()),
                        cpu.pc(), cpu.cp15_ttbr());
        }

        if (mmio.poll_loop_detected()) {
            std::printf("[STOP] Poll loop detected at step=%llu; stopping early.\n",
                        static_cast<unsigned long long>(cpu.steps()));
            break;
        }

        if (timer_irq_interval > 0 && mem.mmu_enabled()) {
            uint32_t irq_bit = 0u;
            if (headless || display.frame_count() < 1) {
                if ((cpu.steps() % timer_irq_interval) == 0) {
                    irq_bit = ((timer_tick_idx++ & 7u) == 0u) ? 0x00010200u : 0x00020200u;
                }
            } else if ((cpu.steps() & 0x3FFu) == 0) {
                LARGE_INTEGER now_qpc{};
                QueryPerformanceCounter(&now_qpc);
                if (next_t1_qpc == 0) {
                    next_t1_qpc = now_qpc.QuadPart + static_cast<int64_t>(timer1_period_sec * static_cast<double>(qpc_freq.QuadPart));
                }
                if (next_t2_qpc == 0) {
                    next_t2_qpc = now_qpc.QuadPart + static_cast<int64_t>(timer2_period_sec * static_cast<double>(qpc_freq.QuadPart));
                }
                if (now_qpc.QuadPart >= next_t1_qpc) {
                    next_t1_qpc = now_qpc.QuadPart + static_cast<int64_t>(timer1_period_sec * static_cast<double>(qpc_freq.QuadPart));
                    if (timer1_enabled || !timer2_enabled) {
                        irq_bit = 0x00020200u; // Timer 1: Bit 17 (1000 ms OS tick)
                    }
                } else if (now_qpc.QuadPart >= next_t2_qpc) {
                    next_t2_qpc = now_qpc.QuadPart + static_cast<int64_t>(timer2_period_sec * static_cast<double>(qpc_freq.QuadPart));
                    if (timer2_enabled || !timer1_enabled) {
                        irq_bit = 0x00010200u; // Timer 2: Bit 16 (5 ms scan/animation tick)
                    }
                }
            }
            if (irq_bit != 0u) {
                mem.write8(0x30d96fcfu, 0u, 0u); // Keep g_batlowflag (0x30d96fcf) = 0
                mmio.set_irq_bit(irq_bit);
                if ((cpu.cpsr() & 0x80u) == 0 && mmio.has_pending_irq()) {
                    cpu.raise_irq();
                }
            }
        }
    }

    if (!headless && mem.mmu_enabled() && display.frame_count() >= 2) {
        constexpr uint32_t kProfileVa = 0x30d7a2d0u;
        constexpr uint32_t kProfileSize = 116164u;
        std::vector<uint8_t> prof(kProfileSize);
        bool any_nz = false;
        for (uint32_t i = 0; i < kProfileSize; ++i) {
            uint8_t b = mem.read8(kProfileVa + i, 0u);
            prof[i] = b;
            if (b != 0u) any_nz = true;
        }
        if (any_nz) {
            namespace fs = std::filesystem;
            std::error_code ec;
            fs::create_directories(L"emu_overlay\\F\\SYSTEM", ec);
            if (FILE* fp = _wfopen(L"emu_overlay\\F\\SYSTEM\\profile.dat", L"wb")) {
                std::fwrite(prof.data(), 1, prof.size(), fp);
                std::fclose(fp);
            }
            fs::create_directories(L"emu_overlay\\A", ec);
            if (FILE* fp = _wfopen(L"emu_overlay\\A\\profile.dat", L"wb")) {
                uint8_t vol = mem.read8(0x30d7a2f6u, 0u);
                std::fwrite(&vol, 1, 1, fp);
                std::fclose(fp);
            }
            std::printf("[SAVE] Auto-saved F:/SYSTEM/profile.dat (%u bytes) and A:/profile.dat\n",
                        kProfileSize);
        }
    }

    audio.stop();

    if (!headless) {
        timeEndPeriod(1);
    }

    if (!uart_line.empty()) {
        std::printf("[UART] %s\n", uart_line.c_str());
    }

    if (!dump_fb_path.empty()) {
        if (display.save_bmp(dump_fb_path)) {
            std::printf("[LCD] Saved final framebuffer (%llu frames, non_black=%u) to %s\n",
                        static_cast<unsigned long long>(display.frame_count()),
                        display.last_non_black_pixels(),
                        dump_fb_path.c_str());
        }
    }

    std::printf("\n=== Execution Summary ===\n");
    std::printf("Steps executed: %llu, LCD frames: %llu (non_black=%u)\n",
                static_cast<unsigned long long>(cpu.steps()),
                static_cast<unsigned long long>(display.frame_count()),
                display.last_non_black_pixels());
    cpu.dump_regs();
    cpu.dump_recent_pcs(stdout);

    if (dump_regs) {
        std::printf("\n=== Register Dump ===\n");
        cpu.dump_regs();
    }

    std::vector<std::pair<uint32_t, MmioAccessStat>> sorted_mmio(
        mmio.stats().begin(), mmio.stats().end());
    std::sort(sorted_mmio.begin(), sorted_mmio.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });

    std::printf("\n=== MMIO Registers Touched (%zu) ===\n", sorted_mmio.size());
    for (const auto& [addr, st] : sorted_mmio) {
        std::printf("  0x%08x : reads=%-8llu writes=%-8llu last=0x%08x\n",
                    addr,
                    static_cast<unsigned long long>(st.reads),
                    static_cast<unsigned long long>(st.writes),
                    st.last_val);
    }

    Logger::shutdown();
    return 0;
}
