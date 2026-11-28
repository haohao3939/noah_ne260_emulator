#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static std::wstring gbk_to_wide(const char* s, size_t max_len) {
    size_t len = 0;
    while (len < max_len && s[len] != '\0') {
        ++len;
    }
    if (len == 0) {
        return L"";
    }
    int needed = MultiByteToWideChar(936, 0, s, static_cast<int>(len), nullptr, 0);
    if (needed <= 0) {
        // Fallback to CP_ACP if 936 is unavailable
        needed = MultiByteToWideChar(CP_ACP, 0, s, static_cast<int>(len), nullptr, 0);
        if (needed <= 0) {
            return L"";
        }
        std::wstring out(needed, L'\0');
        MultiByteToWideChar(CP_ACP, 0, s, static_cast<int>(len), out.data(), needed);
        return out;
    }
    std::wstring out(needed, L'\0');
    MultiByteToWideChar(936, 0, s, static_cast<int>(len), out.data(), needed);
    return out;
}

static uint32_t read_u32_le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

static bool verify_checksum_ab(const fs::path& out_root) {
    fs::path chk_path = out_root / L"B" / L"NE260_ChkSum_ab.bin";
    FILE* f = _wfopen(chk_path.c_str(), L"rb");
    if (!f) {
        std::cerr << "[WARN] Could not open NE260_ChkSum_ab.bin for verification.\n";
        return false;
    }

    uint8_t hdr[16]{};
    if (fread(hdr, 1, 16, f) != 16 || std::memcmp(hdr, "CHECKSUM", 8) != 0) {
        std::cerr << "[ERR] Invalid NE260_ChkSum_ab.bin header.\n";
        fclose(f);
        return false;
    }

    uint32_t count = read_u32_le(hdr + 8);
    std::cout << "\nVerifying NE260_ChkSum_ab.bin (" << count << " entries)...\n";

    uint32_t passed = 0;
    uint32_t failed = 0;
    std::vector<uint8_t> buf(65536);

    for (uint32_t i = 0; i < count; ++i) {
        uint8_t entry[264]{};
        if (fread(entry, 1, 264, f) != 264) {
            std::cerr << "[ERR] Unexpected EOF in NE260_ChkSum_ab.bin at entry " << i << "\n";
            fclose(f);
            return false;
        }
        uint32_t expected_sum = read_u32_le(entry);
        std::wstring rel_w = gbk_to_wide(reinterpret_cast<const char*>(entry + 4), 260);
        // Convert "A:/foo" or "B:/foo" -> out_root / "A" / "foo"
        if (rel_w.size() >= 3 && rel_w[1] == L':' && (rel_w[2] == L'/' || rel_w[2] == L'\\')) {
            std::wstring drive(1, rel_w[0]);
            std::wstring rest = rel_w.substr(3);
            for (wchar_t& c : rest) {
                if (c == L'/') c = L'\\';
            }
            fs::path target = out_root / drive / rest;
            FILE* tf = _wfopen(target.c_str(), L"rb");
            if (!tf) {
                std::wcerr << L"  [FAIL] Missing file: " << target.wstring() << L"\n";
                ++failed;
                continue;
            }
            uint32_t actual_sum = 0;
            while (true) {
                size_t n = fread(buf.data(), 1, buf.size(), tf);
                if (n == 0) break;
                for (size_t j = 0; j < n; ++j) {
                    actual_sum += buf[j];
                }
            }
            fclose(tf);
            if (actual_sum == expected_sum) {
                ++passed;
            } else {
                std::wcerr << L"  [FAIL] Checksum mismatch for " << rel_w
                           << L": expected 0x" << std::hex << expected_sum
                           << L", got 0x" << actual_sum << std::dec << L"\n";
                ++failed;
            }
        } else {
            std::wcerr << L"  [WARN] Unrecognized path format: " << rel_w << L"\n";
            ++failed;
        }
    }
    fclose(f);
    std::cout << "Checksum verification: " << passed << "/" << count << " passed";
    if (failed > 0) {
        std::cout << ", " << failed << " failed";
    }
    std::cout << ".\n";
    return failed == 0;
}

int main(int argc, char* argv[]) {
    if (argc < 3) {
        std::cerr << "Usage: unpack_upg <input.upg> <output_dir>\n";
        return 1;
    }

    fs::path upg_path = fs::u8path(argv[1]);
    fs::path out_root = fs::u8path(argv[2]);

    FILE* in = _wfopen(upg_path.c_str(), L"rb");
    if (!in) {
        std::cerr << "[ERR] Cannot open input file: " << argv[1] << "\n";
        return 1;
    }

    _fseeki64(in, 0, SEEK_END);
    uint64_t total_size = static_cast<uint64_t>(_ftelli64(in));
    _fseeki64(in, 0, SEEK_SET);

    uint8_t header[44]{};
    if (fread(header, 1, 44, in) != 44) {
        std::cerr << "[ERR] Failed to read 44-byte UPG header.\n";
        fclose(in);
        return 1;
    }

    if (std::memcmp(header, "*u*p*g*", 7) != 0) {
        std::cerr << "[ERR] Invalid UPG magic.\n";
        fclose(in);
        return 1;
    }

    uint8_t version = header[7];
    char key_buf[33]{};
    std::memcpy(key_buf, header + 8, 32);
    uint32_t count = read_u32_le(header + 40);

    std::cout << "UPG version: 0x" << std::hex << static_cast<int>(version) << std::dec
              << ", key: \"" << key_buf << "\", entries: " << count << "\n";

    std::vector<uint8_t> copy_buf(1024 * 1024);

    for (uint32_t i = 0; i < count; ++i) {
        uint8_t entry_hdr[264]{};
        if (fread(entry_hdr, 1, 264, in) != 264) {
            std::cerr << "[ERR] Unexpected EOF reading entry header " << i << "\n";
            fclose(in);
            return 1;
        }

        std::wstring drive_w = gbk_to_wide(reinterpret_cast<const char*>(entry_hdr), 4);
        std::wstring name_w = gbk_to_wide(reinterpret_cast<const char*>(entry_hdr + 4), 256);
        uint32_t file_size = read_u32_le(entry_hdr + 260);

        std::wstring drive_dir = drive_w;
        if (drive_dir.size() >= 1) {
            drive_dir = std::wstring(1, drive_dir[0]);
        }
        for (wchar_t& c : name_w) {
            if (c == L'/') c = L'\\';
        }

        fs::path out_path = out_root / drive_dir / name_w;
        fs::create_directories(out_path.parent_path());

        FILE* out = _wfopen(out_path.c_str(), L"wb");
        if (!out) {
            std::wcerr << L"[ERR] Failed to create output file: " << out_path.wstring() << L"\n";
            fclose(in);
            return 1;
        }

        uint32_t rem = file_size;
        while (rem > 0) {
            uint32_t chunk = rem < copy_buf.size() ? rem : static_cast<uint32_t>(copy_buf.size());
            size_t nr = fread(copy_buf.data(), 1, chunk, in);
            if (nr != chunk) {
                std::cerr << "[ERR] Unexpected EOF reading payload for entry " << i << "\n";
                fclose(out);
                fclose(in);
                return 1;
            }
            if (fwrite(copy_buf.data(), 1, nr, out) != nr) {
                std::cerr << "[ERR] Failed writing payload for entry " << i << "\n";
                fclose(out);
                fclose(in);
                return 1;
            }
            rem -= chunk;
        }
        fclose(out);
    }

    uint64_t final_pos = static_cast<uint64_t>(_ftelli64(in));
    fclose(in);

    std::cout << "Extracted " << count << " files. Final offset: " << final_pos
              << " / " << total_size << " (remaining: " << (total_size - final_pos) << " bytes)\n";

    if (final_pos != total_size) {
        std::cerr << "[ERR] Trailing bytes remain in UPG!\n";
        return 1;
    }

    if (!verify_checksum_ab(out_root)) {
        return 1;
    }

    return 0;
}
