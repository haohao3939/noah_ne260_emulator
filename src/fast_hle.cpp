#include "fast_hle.hpp"
#include "arm_cpu.hpp"
#include "memory.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace {

constexpr std::array<uint32_t, 256> make_crc32_table() {
    std::array<uint32_t, 256> tbl{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint32_t c = i;
        for (int k = 0; k < 8; ++k) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        tbl[i] = c;
    }
    return tbl;
}

constexpr auto kCrc32Table = make_crc32_table();

uint8_t paeth_predictor(int a, int b, int c) {
    int p = a + b - c;
    int pa = std::abs(p - a);
    int pb = std::abs(p - b);
    int pc = std::abs(p - c);
    if (pa <= pb && pa <= pc) return static_cast<uint8_t>(a);
    if (pb <= pc) return static_cast<uint8_t>(b);
    return static_cast<uint8_t>(c);
}

} // namespace

void install_fast_hle(ArmCpu& cpu) {
    // 1. 0x301F32FC: memcmp(a, b, len)
    cpu.add_hook(0x301F32FCu, [](ArmCpu& c) -> bool {
        int32_t res = c.mem().compare_bytes(c.reg(0), c.reg(1), c.reg(2), c.pc());
        c.set_reg(0, static_cast<uint32_t>(res));
        c.return_from_call();
        return true;
    });

    // 2. 0x301F337C: memcpy(dst, src, len)
    cpu.add_hook(0x301F337Cu, [](ArmCpu& c) -> bool {
        c.mem().copy_bytes(c.reg(0), c.reg(1), c.reg(2), c.pc());
        c.return_from_call();
        return true;
    });

    // 3. 0x301F3414: memmove(dst, src, len)
    cpu.add_hook(0x301F3414u, [](ArmCpu& c) -> bool {
        c.mem().copy_bytes(c.reg(0), c.reg(1), c.reg(2), c.pc());
        c.return_from_call();
        return true;
    });

    // 4. 0x301F34F0: memset(dst, val, len)
    cpu.add_hook(0x301F34F0u, [](ArmCpu& c) -> bool {
        c.mem().fill_bytes(c.reg(0), static_cast<uint8_t>(c.reg(1) & 0xFFu), c.reg(2), c.pc());
        c.return_from_call();
        return true;
    });

    // 5. 0x301FBE64: __udivsi3(num, den)
    cpu.add_hook(0x301FBE64u, [](ArmCpu& c) -> bool {
        uint32_t den = c.reg(1);
        if (den == 0u) return false;
        c.set_reg(0, c.reg(0) / den);
        c.return_from_call();
        return true;
    });

    // 6. 0x301FBEFC: __divsi3(num, den)
    cpu.add_hook(0x301FBEFCu, [](ArmCpu& c) -> bool {
        int32_t num = static_cast<int32_t>(c.reg(0));
        int32_t den = static_cast<int32_t>(c.reg(1));
        if (den == 0) return false;
        if (num == INT32_MIN && den == -1) {
            c.set_reg(0, static_cast<uint32_t>(INT32_MIN));
        } else {
            c.set_reg(0, static_cast<uint32_t>(num / den));
        }
        c.return_from_call();
        return true;
    });

    // 7. 0x301FBFAC: __umodsi3(num, den)
    cpu.add_hook(0x301FBFACu, [](ArmCpu& c) -> bool {
        uint32_t den = c.reg(1);
        if (den == 0u) return false;
        c.set_reg(0, c.reg(0) % den);
        c.return_from_call();
        return true;
    });

    // 8. 0x301FC06C: __modsi3(num, den)
    cpu.add_hook(0x301FC06Cu, [](ArmCpu& c) -> bool {
        int32_t num = static_cast<int32_t>(c.reg(0));
        int32_t den = static_cast<int32_t>(c.reg(1));
        if (den == 0) return false;
        if (num == INT32_MIN && den == -1) {
            c.set_reg(0, 0u);
        } else {
            c.set_reg(0, static_cast<uint32_t>(num % den));
        }
        c.return_from_call();
        return true;
    });

    // 9. 0x30251C80: zlib crc32(crc, buf, len)
    cpu.add_hook(0x30251C80u, [](ArmCpu& c) -> bool {
        uint32_t crc = c.reg(0);
        uint32_t buf_va = c.reg(1);
        uint32_t len = c.reg(2);
        if (buf_va == 0u) {
            c.set_reg(0, 0u);
            c.return_from_call();
            return true;
        }
        crc ^= 0xFFFFFFFFu;
        uint8_t tmp[4096];
        uint32_t off = 0;
        while (off < len) {
            uint32_t chunk = std::min<uint32_t>(len - off, sizeof(tmp));
            c.mem().read_bytes(buf_va + off, tmp, chunk, c.pc());
            for (uint32_t i = 0; i < chunk; ++i) {
                crc = kCrc32Table[(crc ^ tmp[i]) & 0xFFu] ^ (crc >> 8);
            }
            off += chunk;
        }
        c.set_reg(0, crc ^ 0xFFFFFFFFu);
        c.return_from_call();
        return true;
    });

    // 10. 0x30251A10: zlib adler32(adler, buf, len)
    cpu.add_hook(0x30251A10u, [](ArmCpu& c) -> bool {
        uint32_t adler = c.reg(0);
        uint32_t buf_va = c.reg(1);
        uint32_t len = c.reg(2);
        if (buf_va == 0u) {
            c.set_reg(0, 1u);
            c.return_from_call();
            return true;
        }
        uint32_t s1 = adler & 0xFFFFu;
        uint32_t s2 = (adler >> 16) & 0xFFFFu;
        uint8_t tmp[4096];
        uint32_t off = 0;
        while (off < len) {
            uint32_t chunk = std::min<uint32_t>(len - off, sizeof(tmp));
            c.mem().read_bytes(buf_va + off, tmp, chunk, c.pc());
            for (uint32_t i = 0; i < chunk; ++i) {
                s1 += tmp[i];
                if (s1 >= 65521u) s1 -= 65521u;
                s2 += s1;
                if (s2 >= 65521u) s2 -= 65521u;
            }
            off += chunk;
        }
        c.set_reg(0, (s2 << 16) | s1);
        c.return_from_call();
        return true;
    });

    // 11. 0x3024C2F4: PNG unfilter_row(filter_type, cur_row, row_bytes, prev_row, [sp+0]=bpp)
    cpu.add_hook(0x3024C2F4u, [](ArmCpu& c) -> bool {
        uint32_t filter_type = c.reg(0);
        uint32_t cur_va = c.reg(1);
        uint32_t row_bytes = c.reg(2);
        uint32_t prev_va = c.reg(3);
        uint32_t bpp = c.mem().read32(c.reg(13), c.pc());

        if (filter_type == 0u || row_bytes == 0u || cur_va == 0u) {
            c.return_from_call();
            return true;
        }
        if (filter_type > 4u || row_bytes > 65536u || bpp == 0u || bpp > 16u) {
            return false; // Guest fallback
        }

        std::vector<uint8_t> cur(row_bytes);
        c.mem().read_bytes(cur_va, cur.data(), row_bytes, c.pc());

        if (prev_va == 0u) {
            // Matching 0x3024C4A0 when prev_row == NULL: 1/4 -> Sub, 3 -> cur[i] += cur[i-bpp]>>1, 2 -> noop
            if (filter_type == 1u || filter_type == 4u) {
                for (uint32_t i = bpp; i < row_bytes; ++i) {
                    cur[i] = static_cast<uint8_t>(cur[i] + cur[i - bpp]);
                }
            } else if (filter_type == 3u) {
                for (uint32_t i = bpp; i < row_bytes; ++i) {
                    cur[i] = static_cast<uint8_t>(cur[i] + (cur[i - bpp] >> 1));
                }
            }
        } else {
            std::vector<uint8_t> prev(row_bytes);
            c.mem().read_bytes(prev_va, prev.data(), row_bytes, c.pc());
            switch (filter_type) {
                case 1: // Sub
                    for (uint32_t i = bpp; i < row_bytes; ++i) {
                        cur[i] = static_cast<uint8_t>(cur[i] + cur[i - bpp]);
                    }
                    break;
                case 2: // Up
                    for (uint32_t i = 0; i < row_bytes; ++i) {
                        cur[i] = static_cast<uint8_t>(cur[i] + prev[i]);
                    }
                    break;
                case 3: // Average
                    for (uint32_t i = 0; i < row_bytes; ++i) {
                        uint32_t left = (i >= bpp) ? cur[i - bpp] : 0u;
                        cur[i] = static_cast<uint8_t>(cur[i] + ((left + prev[i]) >> 1));
                    }
                    break;
                case 4: // Paeth
                    for (uint32_t i = 0; i < row_bytes; ++i) {
                        int a = (i >= bpp) ? cur[i - bpp] : 0;
                        int b = prev[i];
                        int c_px = (i >= bpp) ? prev[i - bpp] : 0;
                        cur[i] = static_cast<uint8_t>(cur[i] + paeth_predictor(a, b, c_px));
                    }
                    break;
            }
        }

        c.mem().write_bytes(cur_va, cur.data(), row_bytes, c.pc());
        c.return_from_call();
        return true;
    });
}
