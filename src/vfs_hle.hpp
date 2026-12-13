#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class ArmCpu;

class VfsHle {
public:
    VfsHle();
    ~VfsHle();

    void set_drive_root(char drive_upper, const std::wstring& path);
    void set_overlay_root(const std::wstring& path) { overlay_root_ = path; }
    void set_trace(bool enabled) { trace_ = enabled; }

    void install(ArmCpu& cpu);
    bool read_bytes_from_fd(uint32_t fd, uint32_t max_len, std::vector<uint8_t>& out);
    uint64_t current_fd_pos(uint32_t fd) const;
    std::wstring get_fd_path(uint32_t fd) const;
    const std::wstring& last_opened_avi_path() const { return last_opened_avi_path_; }

private:
    struct OpenFile {
        FILE* fp = nullptr;
        uint32_t mode = 0;
        std::wstring host_path;
        std::string guest_path;
    };

    struct ResolvedPath {
        bool valid = false;
        wchar_t drive = L'\0';
        std::wstring base_path;
        std::wstring overlay_path;
        std::wstring norm_key;
    };

    struct FindEntry {
        std::wstring name;
        uint32_t size = 0;
        uint32_t attr = 0;
        uint32_t mtime = 0x3A210000u;
    };

    struct FindHandle {
        std::vector<FindEntry> entries;
        size_t index = 0;
    };

    static std::wstring gbk_to_wide(const std::string& s);
    static std::wstring to_lower_wide(std::wstring s);
    ResolvedPath resolve_guest_path(const std::string& guest_path) const;
    ResolvedPath resolve_guest_wide(const std::wstring& wpath) const;

    uint32_t handle_open(const std::string& path, uint32_t mode);
    uint32_t handle_read(ArmCpu& cpu, uint32_t fd, uint32_t dst_va, uint32_t count);
    uint32_t handle_write(ArmCpu& cpu, uint32_t fd, uint32_t src_va, uint32_t count);
    uint32_t handle_flush(uint32_t fd);
    uint32_t handle_close(uint32_t fd);
    int32_t handle_seek(uint32_t fd, int32_t offset, uint16_t origin);
    uint32_t handle_getlen(uint32_t fd);
    uint32_t handle_delete(const std::string& path);

    std::unordered_map<wchar_t, std::wstring> drive_roots_;
    std::wstring overlay_root_ = L"emu_overlay";
    std::unordered_set<std::wstring> deleted_paths_;
    std::unordered_map<uint32_t, OpenFile> open_files_;
    std::unordered_map<uint32_t, FindHandle> find_handles_;
    std::wstring last_opened_avi_path_;
    uint32_t next_fd_ = 1;
    uint32_t next_find_handle_ = 0x20000001u;
    bool trace_ = false;
};
