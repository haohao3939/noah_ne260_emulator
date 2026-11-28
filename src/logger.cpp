#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "logger.hpp"
#include "arm_cpu.hpp"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <filesystem>
#include <io.h>
#include <mutex>
#include <thread>

namespace fs = std::filesystem;

namespace {

FILE* g_log_fp = nullptr;
std::mutex g_log_mtx;
const ArmCpu* g_cpu = nullptr;
int g_orig_stdout_fd = -1;
int g_orig_stderr_fd = -1;
int g_pipe_read_fd = -1;
std::thread g_tee_thread;
std::atomic<bool> g_initialized{false};
std::atomic<bool> g_in_crash{false};
uint64_t g_start_tick_ms = 0;

void write_raw_log(const char* data, size_t len) {
    if (!g_log_fp || len == 0) return;
    std::fwrite(data, 1, len, g_log_fp);
    std::fflush(g_log_fp);
}

void tee_thread_proc() {
    char buf[4096];
    std::string line_buf;
    line_buf.reserve(512);

    auto flush_line = [&](bool with_nl) {
        uint64_t elapsed = GetTickCount64() - g_start_tick_ms;
        uint64_t total_sec = elapsed / 1000ull;
        uint32_t mins = static_cast<uint32_t>(total_sec / 60ull);
        uint32_t secs = static_cast<uint32_t>(total_sec % 60ull);
        uint32_t ms = static_cast<uint32_t>(elapsed % 1000ull);

        char ts[32];
        int tlen = std::snprintf(ts, sizeof(ts), "[+%02u:%02u.%03u] ", mins, secs, ms);
        std::lock_guard<std::mutex> lk(g_log_mtx);
        if (g_log_fp) {
            if (tlen > 0) std::fwrite(ts, 1, static_cast<size_t>(tlen), g_log_fp);
            if (!line_buf.empty()) std::fwrite(line_buf.data(), 1, line_buf.size(), g_log_fp);
            if (with_nl) std::fputc('\n', g_log_fp);
            std::fflush(g_log_fp);
        }
        line_buf.clear();
    };

    while (true) {
        int n = _read(g_pipe_read_fd, buf, sizeof(buf));
        if (n <= 0) {
            break;
        }
        if (g_orig_stdout_fd >= 0) {
            _write(g_orig_stdout_fd, buf, static_cast<unsigned int>(n));
        }
        for (int i = 0; i < n; ++i) {
            char ch = buf[i];
            if (ch == '\r') continue;
            if (ch == '\n') {
                flush_line(true);
            } else {
                line_buf.push_back(ch);
            }
        }
    }
    if (!line_buf.empty()) {
        flush_line(true);
    }
}

void dump_crash_report(const char* kind, uint32_t code, void* addr) {
    if (g_in_crash.exchange(true)) {
        return;
    }

    char msg[2048];
    int pos = 0;
    pos += std::snprintf(msg + pos, sizeof(msg) - static_cast<size_t>(pos),
                         "\n=== CRASH DETECTED (%s) ===\n"
                         "ExceptionCode=0x%08x ExceptionAddress=%p\n",
                         kind, code, addr);

    if (g_cpu && pos > 0 && static_cast<size_t>(pos) < sizeof(msg)) {
        pos += std::snprintf(
            msg + pos, sizeof(msg) - static_cast<size_t>(pos),
            "Guest ARM State: steps=%llu PC=0x%08x LR=0x%08x SP=0x%08x CPSR=0x%08x (%s)\n"
            "  R0=%08x R1=%08x R2=%08x R3=%08x R4=%08x R5=%08x R6=%08x R7=%08x\n"
            "  R8=%08x R9=%08x R10=%08x R11=%08x R12=%08x\n",
            static_cast<unsigned long long>(g_cpu->steps()),
            g_cpu->pc(), g_cpu->reg(14), g_cpu->reg(13), g_cpu->cpsr(),
            (g_cpu->cpsr() & (1u << 5)) ? "Thumb" : "ARM",
            g_cpu->reg(0), g_cpu->reg(1), g_cpu->reg(2), g_cpu->reg(3),
            g_cpu->reg(4), g_cpu->reg(5), g_cpu->reg(6), g_cpu->reg(7),
            g_cpu->reg(8), g_cpu->reg(9), g_cpu->reg(10), g_cpu->reg(11), g_cpu->reg(12));
    }

    if (g_orig_stderr_fd >= 0 && pos > 0) {
        _write(g_orig_stderr_fd, msg, static_cast<unsigned int>(pos));
    }
    if (g_log_fp && pos > 0) {
        std::fwrite(msg, 1, static_cast<size_t>(pos), g_log_fp);
        if (g_cpu) {
            g_cpu->dump_recent_pcs(g_log_fp);
        }
        std::fflush(g_log_fp);
    }
}

LONG WINAPI seh_exception_filter(EXCEPTION_POINTERS* ep) {
    uint32_t code = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0u;
    void* addr = ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionAddress : nullptr;
    dump_crash_report("Win32 SEH", code, addr);
    return EXCEPTION_EXECUTE_HANDLER;
}

void signal_handler(int sig) {
    dump_crash_report("C Signal", static_cast<uint32_t>(sig), nullptr);
    std::_Exit(128 + sig);
}

void terminate_handler() {
    dump_crash_report("std::terminate", 0u, nullptr);
    std::_Exit(3);
}

} // namespace

namespace Logger {

std::wstring default_log_path() {
    wchar_t exe_buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        fs::path p(exe_buf);
        return (p.parent_path() / L"ne260_emu.log").wstring();
    }
    return L"ne260_emu.log";
}

void init(const std::wstring& log_path) {
    if (g_initialized.exchange(true)) {
        return;
    }
    g_start_tick_ms = GetTickCount64();

    g_log_fp = _wfopen(log_path.c_str(), L"wb");
    if (g_log_fp) {
        setvbuf(g_log_fp, nullptr, _IONBF, 0);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char hdr[256];
        int hlen = std::snprintf(
            hdr, sizeof(hdr),
            "=== Noah NE260 Emulator Log (%04u-%02u-%02u %02u:%02u:%02u.%03u) ===\n",
            st.wYear, st.wMonth, st.wDay,
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
        if (hlen > 0) {
            write_raw_log(hdr, static_cast<size_t>(hlen));
        }
    }

    int pipe_fds[2]{-1, -1};
    if (_pipe(pipe_fds, 65536, _O_BINARY) == 0) {
        g_orig_stdout_fd = _dup(_fileno(stdout));
        g_orig_stderr_fd = _dup(_fileno(stderr));
        g_pipe_read_fd = pipe_fds[0];
        _dup2(pipe_fds[1], _fileno(stdout));
        _dup2(pipe_fds[1], _fileno(stderr));
        _close(pipe_fds[1]);
        setvbuf(stdout, nullptr, _IONBF, 0);
        setvbuf(stderr, nullptr, _IONBF, 0);
        g_tee_thread = std::thread(tee_thread_proc);
    }
    std::atexit(Logger::shutdown);
}

void register_cpu(const ArmCpu* cpu) {
    g_cpu = cpu;
}

void install_crash_handlers() {
    SetUnhandledExceptionFilter(seh_exception_filter);
    std::set_terminate(terminate_handler);
    std::signal(SIGSEGV, signal_handler);
    std::signal(SIGABRT, signal_handler);
    std::signal(SIGFPE, signal_handler);
    std::signal(SIGILL, signal_handler);
}

void shutdown() {
    if (!g_initialized.exchange(false)) {
        return;
    }
    std::fflush(stdout);
    std::fflush(stderr);

    if (g_orig_stdout_fd >= 0) {
        _dup2(g_orig_stdout_fd, _fileno(stdout));
        _close(g_orig_stdout_fd);
        g_orig_stdout_fd = -1;
    }
    if (g_orig_stderr_fd >= 0) {
        _dup2(g_orig_stderr_fd, _fileno(stderr));
        _close(g_orig_stderr_fd);
        g_orig_stderr_fd = -1;
    }
    if (g_tee_thread.joinable()) {
        g_tee_thread.join();
    }
    if (g_pipe_read_fd >= 0) {
        _close(g_pipe_read_fd);
        g_pipe_read_fd = -1;
    }
    if (g_log_fp) {
        std::lock_guard<std::mutex> lk(g_log_mtx);
        const char* footer = "=== Log closed cleanly ===\n";
        std::fwrite(footer, 1, std::strlen(footer), g_log_fp);
        std::fflush(g_log_fp);
        std::fclose(g_log_fp);
        g_log_fp = nullptr;
    }
}

} // namespace Logger
