#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "vfs_hle.hpp"
#include "arm_cpu.hpp"

#include <algorithm>
#include <cwctype>
#include <vector>

namespace fs = std::filesystem;

VfsHle::VfsHle() {
    std::error_code ec;
    drive_roots_[L'A'] = L"extracted\\A";
    drive_roots_[L'B'] = L"extracted\\B";
    drive_roots_[L'C'] = fs::exists(L"extracted\\C", ec)
        ? L"extracted\\C"
        : L"NE260\u70b9\u8bfb\u673aU\u76d8\u51fa\u5382\u6570\u636e";
    drive_roots_[L'F'] = L"emu_overlay\\F";
}

VfsHle::~VfsHle() {
    for (auto& [fd, of] : open_files_) {
        if (of.fp) {
            std::fclose(of.fp);
        }
    }
    open_files_.clear();
}

void VfsHle::set_drive_root(char drive_upper, const std::wstring& path) {
    wchar_t d = static_cast<wchar_t>(std::towupper(static_cast<wchar_t>(drive_upper)));
    drive_roots_[d] = path;
}

std::wstring VfsHle::gbk_to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(936, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return L"";
        std::wstring out(n, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
        return out;
    }
    std::wstring out(n, L'\0');
    MultiByteToWideChar(936, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring VfsHle::to_lower_wide(std::wstring s) {
    for (wchar_t& c : s) {
        c = static_cast<wchar_t>(std::towlower(c));
    }
    return s;
}

VfsHle::ResolvedPath VfsHle::resolve_guest_wide(const std::wstring& w) const {
    ResolvedPath res;
    if (w.size() < 2 || w[1] != L':') {
        return res;
    }

    wchar_t drive = static_cast<wchar_t>(std::towupper(w[0]));
    auto it = drive_roots_.find(drive);
    if (it == drive_roots_.end()) {
        return res;
    }

    std::wstring rel = w.substr(2);
    for (wchar_t& c : rel) {
        if (c == L'/') c = L'\\';
    }
    while (!rel.empty() && rel.front() == L'\\') {
        rel.erase(rel.begin());
    }
    while (!rel.empty() && rel.back() == L'\\') {
        rel.pop_back();
    }
    if (rel.find(L"..") != std::wstring::npos) {
        return res;
    }

    res.valid = true;
    res.drive = drive;
    res.base_path = rel.empty() ? it->second : (fs::path(it->second) / rel).wstring();
    res.overlay_path = rel.empty()
        ? (fs::path(overlay_root_) / std::wstring(1, drive)).wstring()
        : (fs::path(overlay_root_) / std::wstring(1, drive) / rel).wstring();
    res.norm_key = to_lower_wide(std::wstring(1, drive) + L":" + rel);
    return res;
}

VfsHle::ResolvedPath VfsHle::resolve_guest_path(const std::string& guest_path) const {
    return resolve_guest_wide(gbk_to_wide(guest_path));
}

uint32_t VfsHle::handle_open(const std::string& path, uint32_t mode) {
    ResolvedPath rp = resolve_guest_path(path);
    if (!rp.valid) {
        std::printf("[VFS OPEN FAIL] invalid path='%s' mode=%u\n", path.c_str(), mode);
        return 0xFFFFFFFFu;
    }

    FILE* fp = nullptr;
    std::wstring chosen;

    if (mode == 0u) {
        if (deleted_paths_.count(rp.norm_key)) {
            if (trace_) {
                std::printf("[VFS OPEN] '%s' mode=0 -> deleted\n", path.c_str());
            }
            return 0xFFFFFFFFu;
        }
        if (fs::exists(rp.overlay_path)) {
            chosen = rp.overlay_path;
        } else {
            chosen = rp.base_path;
        }
        fp = _wfopen(chosen.c_str(), L"rb");
    } else {
        // Write / create / read-write -> always use overlay_root_
        deleted_paths_.erase(rp.norm_key);
        std::error_code ec;
        fs::create_directories(fs::path(rp.overlay_path).parent_path(), ec);
        if (mode == 2u && !fs::exists(rp.overlay_path) && fs::exists(rp.base_path)) {
            fs::copy_file(rp.base_path, rp.overlay_path, fs::copy_options::overwrite_existing, ec);
        }
        const wchar_t* fmode = (mode == 1u) ? L"wb+" : L"rb+";
        fp = _wfopen(rp.overlay_path.c_str(), fmode);
        if (!fp && mode != 1u) {
            fp = _wfopen(rp.overlay_path.c_str(), L"wb+");
        }
        chosen = rp.overlay_path;
    }

    if (!fp) {
        std::printf("[VFS OPEN MISS] '%s' mode=%u\n", path.c_str(), mode);
        return 0xFFFFFFFFu;
    }

    uint32_t fd = next_fd_++;
    open_files_[fd] = OpenFile{fp, mode, chosen, path};
    std::printf("[VFS OPEN] '%s' mode=%u -> fd=%u\n", path.c_str(), mode, fd);
    return fd;
}

uint32_t VfsHle::handle_read(ArmCpu& cpu, uint32_t fd, uint32_t dst_va, uint32_t count) {
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return 0u;
    }
    if (count == 0u) return 0u;

    std::vector<uint8_t> buf(count);
    size_t nr = std::fread(buf.data(), 1, count, it->second.fp);
    if (nr > 0) {
        cpu.mem().write_bytes(dst_va, buf.data(), static_cast<uint32_t>(nr), cpu.pc());
    }
    if (trace_) {
        std::printf("[VFS READ] fd=%u dst=0x%08x req=%u -> %zu\n",
                    fd, dst_va, count, nr);
    }
    return static_cast<uint32_t>(nr);
}

uint32_t VfsHle::handle_write(ArmCpu& cpu, uint32_t fd, uint32_t src_va, uint32_t count) {
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return 0u;
    }
    if (count == 0u) return 0u;

    std::vector<uint8_t> buf(count);
    cpu.mem().read_bytes(src_va, buf.data(), count, cpu.pc());
    size_t nw = std::fwrite(buf.data(), 1, count, it->second.fp);
    if (trace_) {
        std::printf("[VFS WRITE] fd=%u src=0x%08x req=%u -> %zu\n",
                    fd, src_va, count, nw);
    }
    return static_cast<uint32_t>(nw);
}

uint32_t VfsHle::handle_flush(uint32_t fd) {
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return 0u;
    }
    std::fflush(it->second.fp);
    return 1u;
}

uint32_t VfsHle::handle_close(uint32_t fd) {
    auto it = open_files_.find(fd);
    if (it == open_files_.end()) {
        return 1u;
    }
    if (it->second.fp) {
        std::fclose(it->second.fp);
    }
    if (trace_) {
        std::printf("[VFS CLOSE] fd=%u ('%s')\n", fd, it->second.guest_path.c_str());
    }
    open_files_.erase(it);
    return 1u;
}

int32_t VfsHle::handle_seek(uint32_t fd, int32_t offset, uint16_t origin) {
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return -1;
    }
    int whence = SEEK_SET;
    if (origin == 1u) whence = SEEK_CUR;
    else if (origin == 2u) whence = SEEK_END;
    if (_fseeki64(it->second.fp, static_cast<int64_t>(offset), whence) != 0) {
        return -1;
    }
    int64_t pos = _ftelli64(it->second.fp);
    if (trace_) {
        std::printf("[VFS SEEK] fd=%u off=%d orig=%u -> %lld\n",
                    fd, offset, static_cast<unsigned>(origin), static_cast<long long>(pos));
    }
    return static_cast<int32_t>(pos);
}

uint32_t VfsHle::handle_getlen(uint32_t fd) {
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return 0xFFFFFFFFu;
    }
    int64_t cur = _ftelli64(it->second.fp);
    _fseeki64(it->second.fp, 0, SEEK_END);
    int64_t end = _ftelli64(it->second.fp);
    _fseeki64(it->second.fp, cur, SEEK_SET);
    if (trace_) {
        std::printf("[VFS LEN] fd=%u -> %lld\n", fd, static_cast<long long>(end));
    }
    return static_cast<uint32_t>(end);
}

bool VfsHle::read_bytes_from_fd(uint32_t fd, uint32_t max_len, std::vector<uint8_t>& out) {
    out.clear();
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return false;
    }
    FILE* fp = it->second.fp;
    int64_t cur = _ftelli64(fp);
    if (cur < 0) cur = 0;
    _fseeki64(fp, 0, SEEK_END);
    int64_t end = _ftelli64(fp);
    _fseeki64(fp, cur, SEEK_SET);
    if (end <= cur) {
        return false;
    }
    uint64_t avail = static_cast<uint64_t>(end - cur);
    constexpr uint64_t kMaxAudioBytes = 32ull * 1024ull * 1024ull;
    uint64_t to_read = (max_len == 0u || max_len > kMaxAudioBytes) ? std::min(avail, kMaxAudioBytes)
                                                                  : std::min<uint64_t>(avail, max_len);
    if (to_read == 0) {
        return false;
    }
    out.resize(static_cast<size_t>(to_read));
    size_t nr = std::fread(out.data(), 1, out.size(), fp);
    out.resize(nr);
    _fseeki64(fp, cur, SEEK_SET);
    return !out.empty();
}

uint64_t VfsHle::current_fd_pos(uint32_t fd) const {
    auto it = open_files_.find(fd);
    if (it == open_files_.end() || !it->second.fp) {
        return 0;
    }
    int64_t pos = _ftelli64(it->second.fp);
    return (pos > 0) ? static_cast<uint64_t>(pos) : 0;
}

std::wstring VfsHle::get_fd_path(uint32_t fd) const {
    auto it = open_files_.find(fd);
    if (it == open_files_.end()) {
        return {};
    }
    return it->second.host_path;
}

uint32_t VfsHle::handle_delete(const std::string& path) {
    ResolvedPath rp = resolve_guest_path(path);
    if (!rp.valid) {
        return 0u;
    }
    deleted_paths_.insert(rp.norm_key);
    std::error_code ec;
    fs::remove(rp.overlay_path, ec);
    std::printf("[VFS DELETE] '%s' (overlay only)\n", path.c_str());
    return 1u;
}

static std::wstring read_guest_path_wide(ArmCpu& cpu, uint32_t va) {
    if (va == 0) return L"";
    uint8_t b0 = cpu.mem().read8(va, cpu.pc());
    uint8_t b1 = cpu.mem().read8(va + 1u, cpu.pc());
    if (b0 != 0 && b1 == 0) {
        // UTF-16LE string (TCHAR*)
        std::wstring w;
        w.reserve(64);
        for (uint32_t i = 0; i < 260; ++i) {
            uint16_t ch = cpu.mem().read16(va + i * 2u, cpu.pc());
            if (ch == 0) break;
            w.push_back(static_cast<wchar_t>(ch));
        }
        return w;
    }
    std::string s = cpu.mem().read_cstring(va, 260, cpu.pc());
    // Convert GBK to wide
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(936, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        n = MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
        if (n <= 0) return L"";
        std::wstring out(n, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
        return out;
    }
    std::wstring out(n, L'\0');
    MultiByteToWideChar(936, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

static std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

static bool wildcard_match_wide(const std::wstring& mask, const std::wstring& name) {
    if (mask.empty() || mask == L"*" || mask == L"*.*") {
        return true;
    }
    size_t mi = 0, ni = 0, star = std::wstring::npos, match = 0;
    while (ni < name.size()) {
        wchar_t nc = static_cast<wchar_t>(std::towlower(name[ni]));
        if (mi < mask.size()) {
            wchar_t mc = static_cast<wchar_t>(std::towlower(mask[mi]));
            if (mc == L'?' || mc == nc) {
                ++mi;
                ++ni;
                continue;
            }
            if (mc == L'*') {
                star = mi++;
                match = ni;
                continue;
            }
        }
        if (star != std::wstring::npos) {
            mi = star + 1;
            ni = ++match;
            continue;
        }
        return false;
    }
    while (mi < mask.size() && mask[mi] == L'*') {
        ++mi;
    }
    return mi == mask.size();
}

static uint32_t write_guest_wide_scratch(ArmCpu& cpu, const std::wstring& name) {
    constexpr uint32_t kScratchVa = 0x0000f000u;
    size_t n = std::min<size_t>(name.size(), 255u);
    for (size_t i = 0; i < n; ++i) {
        cpu.mem().write16(kScratchVa + static_cast<uint32_t>(i * 2u),
                          static_cast<uint16_t>(name[i]), cpu.pc());
    }
    cpu.mem().write16(kScratchVa + static_cast<uint32_t>(n * 2u), 0u, cpu.pc());
    return kScratchVa;
}

void VfsHle::install(ArmCpu& cpu) {
    // 0x3004297c (inside FS_Init, right AFTER 0x3025f664 populates 0x3032f098 callback table):
    // Skip Nand_Init & NAND medium mount, jump to FS_Init's clean return-0 epilogue (0x30042c70).
    cpu.add_hook(0x3004297cu, [](ArmCpu& c) -> bool {
        c.set_reg(15, 0x30042c70u);
        return true;
    });

    // 0x3006732c: File_OpenCore(const TCHAR* path, uint32_t mode)
    cpu.add_hook(0x3006732cu, [this](ArmCpu& c) -> bool {
        std::wstring wpath = read_guest_path_wide(c, c.reg(0));
        uint32_t mode = c.reg(1);
        std::string u8 = wide_to_utf8(wpath);
        ResolvedPath rp = resolve_guest_wide(wpath);
        if (!rp.valid) {
            std::printf("[VFS OPEN FAIL] invalid path='%s' mode=%u\n", u8.c_str(), mode);
            c.set_reg(0, 0xFFFFFFFFu);
            c.return_from_call();
            return true;
        }
        FILE* fp = nullptr;
        std::wstring chosen;
        if (mode == 0u) {
            if (deleted_paths_.count(rp.norm_key)) {
                c.set_reg(0, 0xFFFFFFFFu);
                c.return_from_call();
                return true;
            }
            chosen = fs::exists(rp.overlay_path) ? rp.overlay_path : rp.base_path;
            fp = _wfopen(chosen.c_str(), L"rb");
        } else {
            deleted_paths_.erase(rp.norm_key);
            std::error_code ec;
            fs::create_directories(fs::path(rp.overlay_path).parent_path(), ec);
            if (mode == 2u && !fs::exists(rp.overlay_path) && fs::exists(rp.base_path)) {
                fs::copy_file(rp.base_path, rp.overlay_path, fs::copy_options::overwrite_existing, ec);
            }
            const wchar_t* fmode = (mode == 1u) ? L"wb+" : L"rb+";
            fp = _wfopen(rp.overlay_path.c_str(), fmode);
            if (!fp && mode != 1u) {
                fp = _wfopen(rp.overlay_path.c_str(), L"wb+");
            }
            chosen = rp.overlay_path;
        }
        if (!fp) {
            std::printf("[VFS OPEN MISS] '%s' mode=%u\n", u8.c_str(), mode);
            c.set_reg(0, 0xFFFFFFFFu);
            c.return_from_call();
            return true;
        }
        uint32_t fd = next_fd_++;
        open_files_[fd] = OpenFile{fp, mode, chosen, u8};
        if (to_lower_wide(fs::path(chosen).extension().wstring()) == L".avi") {
            std::error_code ec;
            last_opened_avi_path_ = fs::absolute(chosen, ec).wstring();
        }
        std::printf("[VFS OPEN] '%s' mode=%u -> fd=%u\n", u8.c_str(), mode, fd);
        c.set_reg(0, fd);
        c.return_from_call();
        return true;
    });

    // 0x30067844: File_Read(fd, dst_va, count)
    cpu.add_hook(0x30067844u, [this](ArmCpu& c) -> bool {
        c.set_reg(0, handle_read(c, c.reg(0), c.reg(1), c.reg(2)));
        c.return_from_call();
        return true;
    });

    // 0x30067870: File_Write(fd, src_va, count)
    cpu.add_hook(0x30067870u, [this](ArmCpu& c) -> bool {
        c.set_reg(0, handle_write(c, c.reg(0), c.reg(1), c.reg(2)));
        c.return_from_call();
        return true;
    });

    // 0x300678b4: File_Flush(fd)
    cpu.add_hook(0x300678b4u, [this](ArmCpu& c) -> bool {
        c.set_reg(0, handle_flush(c.reg(0)));
        c.return_from_call();
        return true;
    });

    // 0x3006754c: File_Close(fd)
    cpu.add_hook(0x3006754cu, [this](ArmCpu& c) -> bool {
        c.set_reg(0, handle_close(c.reg(0)));
        c.return_from_call();
        return true;
    });

    // 0x30067918: File_Seek(fd, offset, origin)
    cpu.add_hook(0x30067918u, [this](ArmCpu& c) -> bool {
        int32_t off = static_cast<int32_t>(c.reg(1));
        uint16_t orig = static_cast<uint16_t>(c.reg(2) & 0xFFFFu);
        c.set_reg(0, static_cast<uint32_t>(handle_seek(c.reg(0), off, orig)));
        c.return_from_call();
        return true;
    });

    // 0x300678e4: File_GetLen(fd)
    cpu.add_hook(0x300678e4u, [this](ArmCpu& c) -> bool {
        c.set_reg(0, handle_getlen(c.reg(0)));
        c.return_from_call();
        return true;
    });

    // 0x30067988: File_Delete(const TCHAR* path)
    cpu.add_hook(0x30067988u, [this](ArmCpu& c) -> bool {
        std::wstring wpath = read_guest_path_wide(c, c.reg(0));
        ResolvedPath rp = resolve_guest_wide(wpath);
        if (!rp.valid) {
            c.set_reg(0, 0u);
        } else {
            deleted_paths_.insert(rp.norm_key);
            std::error_code ec;
            fs::remove(rp.overlay_path, ec);
            std::printf("[VFS DELETE] '%s' (overlay only)\n", wide_to_utf8(wpath).c_str());
            c.set_reg(0, 1u);
        }
        c.return_from_call();
        return true;
    });

    // 0x3006757c: File_Stat(const TCHAR* path) -> handle (or 0xFFFFFFFF)
    cpu.add_hook(0x3006757cu, [this](ArmCpu& c) -> bool {
        std::wstring wpath = read_guest_path_wide(c, c.reg(0));
        ResolvedPath rp = resolve_guest_wide(wpath);
        if (!rp.valid || deleted_paths_.count(rp.norm_key)) {
            c.set_reg(0, 0xFFFFFFFFu);
            c.return_from_call();
            return true;
        }
        std::error_code ec;
        std::wstring target;
        if (fs::exists(rp.overlay_path, ec)) {
            target = rp.overlay_path;
        } else if (fs::exists(rp.base_path, ec)) {
            target = rp.base_path;
        } else {
            c.set_reg(0, 0xFFFFFFFFu);
            c.return_from_call();
            return true;
        }
        bool is_dir = fs::is_directory(target, ec);
        uint32_t fsize = 0;
        if (!is_dir) {
            auto sz = fs::file_size(target, ec);
            if (!ec) fsize = static_cast<uint32_t>(std::min<uintmax_t>(sz, 0xFFFFFFFFu));
        }
        FindHandle fh;
        fh.entries.push_back(FindEntry{
            fs::path(target).filename().wstring(),
            fsize,
            is_dir ? 0x10u : 0x20u,
            0x3A210000u
        });
        uint32_t h = next_find_handle_++;
        find_handles_[h] = std::move(fh);
        c.set_reg(0, h);
        c.return_from_call();
        return true;
    });

    // 0x30067e6c: File_GetLen variant called via 0x300430ac(fd)
    cpu.add_hook(0x30067e6cu, [this](ArmCpu& c) -> bool {
        c.set_reg(0, handle_getlen(c.reg(0)));
        c.return_from_call();
        return true;
    });

    // 0x30067a24: Fs_FindFirst(const TCHAR* pattern) -> hFind (or 0xFFFFFFFF)
    cpu.add_hook(0x30067a24u, [this](ArmCpu& c) -> bool {
        std::wstring wpattern = read_guest_path_wide(c, c.reg(0));
        size_t sep = wpattern.find_last_of(L"/\\");
        std::wstring dir_part = (sep == std::wstring::npos) ? wpattern : wpattern.substr(0, sep);
        std::wstring mask_part = (sep == std::wstring::npos) ? L"*" : wpattern.substr(sep + 1);
        if (mask_part.empty()) mask_part = L"*";

        ResolvedPath rp = resolve_guest_wide(dir_part);
        if (!rp.valid || deleted_paths_.count(rp.norm_key)) {
            c.set_reg(0, 0xFFFFFFFFu);
            c.return_from_call();
            return true;
        }

        std::unordered_map<std::wstring, FindEntry> merged;
        auto scan_dir = [&](const std::wstring& host_dir) {
            std::error_code ec;
            if (!fs::is_directory(host_dir, ec)) return;
            for (const auto& de : fs::directory_iterator(host_dir, ec)) {
                if (ec) break;
                std::wstring name = de.path().filename().wstring();
                std::wstring key = to_lower_wide(name);
                std::wstring item_norm = rp.norm_key + L"\\" + key;
                if (deleted_paths_.count(item_norm)) continue;
                if (!wildcard_match_wide(mask_part, name)) continue;
                bool is_dir = de.is_directory(ec);
                uint32_t fsize = 0;
                if (!is_dir) {
                    auto sz = de.file_size(ec);
                    if (!ec) fsize = static_cast<uint32_t>(std::min<uintmax_t>(sz, 0xFFFFFFFFu));
                }
                merged[key] = FindEntry{name, fsize, is_dir ? 0x10u : 0x20u, 0x3A210000u};
            }
        };

        scan_dir(rp.base_path);
        scan_dir(rp.overlay_path);

        if (merged.empty()) {
            c.set_reg(0, 0xFFFFFFFFu);
            c.return_from_call();
            return true;
        }

        FindHandle fh;
        fh.entries.reserve(merged.size());
        for (auto& [k, v] : merged) {
            fh.entries.push_back(std::move(v));
        }
        std::sort(fh.entries.begin(), fh.entries.end(), [](const FindEntry& a, const FindEntry& b) {
            bool ad = (a.attr & 0x10u) != 0;
            bool bd = (b.attr & 0x10u) != 0;
            if (ad != bd) return ad > bd;
            return to_lower_wide(a.name) < to_lower_wide(b.name);
        });

        uint32_t h = next_find_handle_++;
        std::printf("[VFS FIND] '%s' -> %zu entries (h=0x%08x)\n",
                    wide_to_utf8(wpattern).c_str(), fh.entries.size(), h);
        find_handles_[h] = std::move(fh);
        c.set_reg(0, h);
        c.return_from_call();
        return true;
    });

    // 0x30067de0: Fs_FindNext(hFind)
    cpu.add_hook(0x30067de0u, [this](ArmCpu& c) -> bool {
        auto it = find_handles_.find(c.reg(0));
        if (it == find_handles_.end()) {
            c.set_reg(0, 0u);
        } else {
            ++it->second.index;
            c.set_reg(0, (it->second.index < it->second.entries.size()) ? 1u : 0u);
        }
        c.return_from_call();
        return true;
    });

    // 0x3006750c / 0x3006752c: Fs_FindClose / File_StatClose
    auto find_close = [this](ArmCpu& c) -> bool {
        find_handles_.erase(c.reg(0));
        c.set_reg(0, 1u);
        c.return_from_call();
        return true;
    };
    cpu.add_hook(0x3006750cu, find_close);
    cpu.add_hook(0x3006752cu, find_close);

    // 0x30067e58: Fs_FindGetAttr(hFind)
    cpu.add_hook(0x30067e58u, [this](ArmCpu& c) -> bool {
        auto it = find_handles_.find(c.reg(0));
        uint32_t attr = (it != find_handles_.end() && it->second.index < it->second.entries.size())
            ? it->second.entries[it->second.index].attr : 0u;
        c.set_reg(0, attr);
        c.return_from_call();
        return true;
    });

    // 0x30067e8c: Fs_FindGetLen(hFind)
    cpu.add_hook(0x30067e8cu, [this](ArmCpu& c) -> bool {
        auto it = find_handles_.find(c.reg(0));
        uint32_t sz = (it != find_handles_.end() && it->second.index < it->second.entries.size())
            ? it->second.entries[it->second.index].size : 0u;
        c.set_reg(0, sz);
        c.return_from_call();
        return true;
    });

    // 0x30067ea0 / 0x30067f70: Fs_FindGetName / Fs_FindGetShortName
    auto find_get_name = [this](ArmCpu& c) -> bool {
        auto it = find_handles_.find(c.reg(0));
        if (it == find_handles_.end() || it->second.index >= it->second.entries.size()) {
            c.set_reg(0, 0u);
        } else {
            c.set_reg(0, write_guest_wide_scratch(c, it->second.entries[it->second.index].name));
        }
        c.return_from_call();
        return true;
    };
    cpu.add_hook(0x30067ea0u, find_get_name);
    cpu.add_hook(0x30067f70u, find_get_name);

    // 0x30067ff0 / 0x3006800c: Fs_FindGetModTime / Fs_FindGetCreateTime
    auto find_get_time = [this](ArmCpu& c) -> bool {
        auto it = find_handles_.find(c.reg(0));
        uint32_t t = (it != find_handles_.end() && it->second.index < it->second.entries.size())
            ? it->second.entries[it->second.index].mtime : 0u;
        c.set_reg(0, t);
        c.return_from_call();
        return true;
    };
    cpu.add_hook(0x30067ff0u, find_get_time);
    cpu.add_hook(0x3006800cu, find_get_time);

    // 0x30068028: Fs_MkDir(const TCHAR* path)
    cpu.add_hook(0x30068028u, [this](ArmCpu& c) -> bool {
        std::wstring wpath = read_guest_path_wide(c, c.reg(0));
        ResolvedPath rp = resolve_guest_wide(wpath);
        if (!rp.valid) {
            c.set_reg(0, 0u);
        } else {
            deleted_paths_.erase(rp.norm_key);
            std::error_code ec;
            fs::create_directories(rp.overlay_path, ec);
            c.set_reg(0, ec ? 0u : 1u);
        }
        c.return_from_call();
        return true;
    });

    // 0x300680b8: Fs_RmDir(const TCHAR* path)
    cpu.add_hook(0x300680b8u, [this](ArmCpu& c) -> bool {
        std::wstring wpath = read_guest_path_wide(c, c.reg(0));
        ResolvedPath rp = resolve_guest_wide(wpath);
        if (!rp.valid) {
            c.set_reg(0, 0u);
        } else {
            deleted_paths_.insert(rp.norm_key);
            std::error_code ec;
            fs::remove_all(rp.overlay_path, ec);
            c.set_reg(0, 1u);
        }
        c.return_from_call();
        return true;
    });

    // 0x30068150: Fs_IsDir(const TCHAR* path)
    cpu.add_hook(0x30068150u, [this](ArmCpu& c) -> bool {
        std::wstring wpath = read_guest_path_wide(c, c.reg(0));
        ResolvedPath rp = resolve_guest_wide(wpath);
        if (!rp.valid || deleted_paths_.count(rp.norm_key)) {
            c.set_reg(0, 0u);
        } else {
            std::error_code ec;
            bool is_d = fs::is_directory(rp.overlay_path, ec) || fs::is_directory(rp.base_path, ec);
            c.set_reg(0, is_d ? 1u : 0u);
        }
        c.return_from_call();
        return true;
    });

    // 0x30067664 / 0x300676fc / 0x30067794: Fs_GetFreeSpace / GetUsedSize / GetTotalSize
    auto fs_get_size = [](ArmCpu& c) -> bool {
        uint32_t out_va = c.reg(1);
        if (out_va != 0) {
            c.mem().write32(out_va + 0u, 0x20000000u, c.pc()); // 512 MB
            c.mem().write32(out_va + 4u, 0u, c.pc());
        }
        c.set_reg(0, 1u);
        c.return_from_call();
        return true;
    };
    cpu.add_hook(0x30067664u, fs_get_size);
    cpu.add_hook(0x300676fcu, fs_get_size);
    cpu.add_hook(0x30067794u, fs_get_size);
}
