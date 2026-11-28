#include "memory.hpp"

#include <cstdio>
#include <cstring>

MemoryBus::MemoryBus(MmioBus& mmio)
    : mmio_(mmio),
      low_sram_(LOW_SRAM_SIZE, 0),
      sdram_(SDRAM_SIZE, 0),
      iram_(IRAM_SIZE, 0) {}

bool MemoryBus::load_binary(const std::wstring& path, uint32_t phys_addr, bool mirror_low_vectors) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) {
        std::fwprintf(stderr, L"[ERR] Failed to open binary: %ls\n", path.c_str());
        return false;
    }
    _fseeki64(f, 0, SEEK_END);
    int64_t sz = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return false;
    }

    uint8_t* dst = ptr_for_phys(phys_addr, static_cast<uint32_t>(sz));
    if (!dst) {
        std::fprintf(stderr, "[ERR] Binary size 0x%llx does not fit at 0x%08x\n",
                     static_cast<unsigned long long>(sz), phys_addr);
        fclose(f);
        return false;
    }

    size_t nr = fread(dst, 1, static_cast<size_t>(sz), f);
    fclose(f);
    if (nr != static_cast<size_t>(sz)) {
        return false;
    }

    if (mirror_low_vectors) {
        size_t copy_len = nr < 4096 ? nr : 4096;
        std::memcpy(low_sram_.data(), dst, copy_len);
        // BootROM signature read at 0x00003934 (0x2020200A = AK3610)
        phys_write32_checked(0x00003934u, 0x2020200Au);
    }

    return true;
}

uint8_t* MemoryBus::ptr_for_phys(uint32_t pa, uint32_t size) {
    if (pa >= SDRAM_BASE && (pa - SDRAM_BASE) + size <= SDRAM_SIZE && size <= SDRAM_SIZE) {
        return sdram_.data() + (pa - SDRAM_BASE);
    }
    if (pa >= IRAM_BASE && (pa - IRAM_BASE) + size <= IRAM_SIZE && size <= IRAM_SIZE) {
        return iram_.data() + (pa - IRAM_BASE);
    }
    if (pa < LOW_SRAM_SIZE && pa + size <= LOW_SRAM_SIZE && size <= LOW_SRAM_SIZE) {
        return low_sram_.data() + pa;
    }
    return nullptr;
}

const uint8_t* MemoryBus::ptr_for_phys(uint32_t pa, uint32_t size) const {
    if (pa >= SDRAM_BASE && (pa - SDRAM_BASE) + size <= SDRAM_SIZE && size <= SDRAM_SIZE) {
        return sdram_.data() + (pa - SDRAM_BASE);
    }
    if (pa >= IRAM_BASE && (pa - IRAM_BASE) + size <= IRAM_SIZE && size <= IRAM_SIZE) {
        return iram_.data() + (pa - IRAM_BASE);
    }
    if (pa < LOW_SRAM_SIZE && pa + size <= LOW_SRAM_SIZE && size <= LOW_SRAM_SIZE) {
        return low_sram_.data() + pa;
    }
    return nullptr;
}

bool MemoryBus::phys_read32_checked(uint32_t pa, uint32_t& out) const {
    const uint8_t* p = ptr_for_phys(pa & ~3u, 4);
    if (!p) return false;
    out = static_cast<uint32_t>(p[0]) |
          (static_cast<uint32_t>(p[1]) << 8) |
          (static_cast<uint32_t>(p[2]) << 16) |
          (static_cast<uint32_t>(p[3]) << 24);
    return true;
}

bool MemoryBus::phys_write32_checked(uint32_t pa, uint32_t val) {
    uint8_t* p = ptr_for_phys(pa & ~3u, 4);
    if (!p) return false;
    p[0] = static_cast<uint8_t>(val & 0xFFu);
    p[1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((val >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((val >> 24) & 0xFFu);
    return true;
}

uint32_t MemoryBus::phys_read32(uint32_t pa) const {
    uint32_t v = 0;
    phys_read32_checked(pa, v);
    return v;
}

bool MemoryBus::translate(uint32_t va, uint32_t& pa, bool /*is_write*/, uint32_t pc) {
    if (!mmu_enabled_) {
        pa = va;
        return true;
    }

    uint32_t l1_idx = va >> 20;
    uint32_t l1_desc_addr = ttbr_ | (l1_idx << 2);
    uint32_t l1_desc = 0;
    if (!phys_read32_checked(l1_desc_addr, l1_desc)) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MMU FAULT] L1 table out of range: pc=0x%08x va=0x%08x ttbr=0x%08x\n",
                        pc, va, ttbr_);
            unmapped_warn_count_++;
        }
        faulted_ = true;
        return false;
    }

    uint32_t l1_type = l1_desc & 3u;
    if (l1_type == 2u) {
        // 1 MB Section
        pa = (l1_desc & 0xFFF00000u) | (va & 0x000FFFFFu);
        return true;
    }
    if (l1_type == 1u) {
        // Coarse page table (256 entries of 4 KB)
        uint32_t l2_base = l1_desc & 0xFFFFFC00u;
        uint32_t l2_idx = (va >> 12) & 0xFFu;
        uint32_t l2_desc = 0;
        if (!phys_read32_checked(l2_base | (l2_idx << 2), l2_desc)) {
            faulted_ = true;
            return false;
        }
        uint32_t l2_type = l2_desc & 3u;
        if (l2_type == 1u) {
            // 64 KB Large Page
            pa = (l2_desc & 0xFFFF0000u) | (va & 0xFFFFu);
            return true;
        }
        if (l2_type == 2u || l2_type == 3u) {
            // 4 KB Small Page (or ARMv5 extended small page)
            pa = (l2_desc & 0xFFFFF000u) | (va & 0xFFFu);
            return true;
        }
    } else if (l1_type == 3u) {
        // Fine page table (1024 entries of 1 KB)
        uint32_t l2_base = l1_desc & 0xFFFFF000u;
        uint32_t l2_idx = (va >> 10) & 0x3FFu;
        uint32_t l2_desc = 0;
        if (!phys_read32_checked(l2_base | (l2_idx << 2), l2_desc)) {
            faulted_ = true;
            return false;
        }
        uint32_t l2_type = l2_desc & 3u;
        if (l2_type == 1u) {
            pa = (l2_desc & 0xFFFF0000u) | (va & 0xFFFFu);
            return true;
        }
        if (l2_type == 2u) {
            pa = (l2_desc & 0xFFFFF000u) | (va & 0xFFFu);
            return true;
        }
        if (l2_type == 3u) {
            pa = (l2_desc & 0xFFFFFC00u) | (va & 0x3FFu);
            return true;
        }
    }

    if (unmapped_warn_count_ < 20) {
        std::printf("[MMU FAULT] Unmapped VA: pc=0x%08x va=0x%08x l1_desc=0x%08x\n",
                    pc, va, l1_desc);
        unmapped_warn_count_++;
    }
    faulted_ = true;
    return false;
}

uint32_t MemoryBus::read32(uint32_t va, uint32_t pc) {
    uint32_t pa = 0;
    if (!translate(va, pa, false, pc)) {
        return 0;
    }
    uint32_t aligned_pa = pa & ~3u;
    if (is_mmio(aligned_pa)) {
        return mmio_.read32(aligned_pa, pc);
    }
    uint32_t out = 0;
    if (!phys_read32_checked(aligned_pa, out)) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MEM R32 UNMAPPED] pc=0x%08x va=0x%08x pa=0x%08x\n", pc, va, pa);
            unmapped_warn_count_++;
        }
        return 0;
    }
    return out;
}

uint16_t MemoryBus::read16(uint32_t va, uint32_t pc) {
    uint32_t pa = 0;
    if (!translate(va, pa, false, pc)) {
        return 0;
    }
    uint32_t aligned_pa = pa & ~1u;
    if (is_mmio(aligned_pa)) {
        return mmio_.read16(aligned_pa, pc);
    }
    const uint8_t* p = ptr_for_phys(aligned_pa, 2);
    if (!p) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MEM R16 UNMAPPED] pc=0x%08x va=0x%08x pa=0x%08x\n", pc, va, pa);
            unmapped_warn_count_++;
        }
        return 0;
    }
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

uint8_t MemoryBus::read8(uint32_t va, uint32_t pc) {
    uint32_t pa = 0;
    if (!translate(va, pa, false, pc)) {
        return 0;
    }
    if (is_mmio(pa)) {
        return mmio_.read8(pa, pc);
    }
    const uint8_t* p = ptr_for_phys(pa, 1);
    if (!p) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MEM R8 UNMAPPED] pc=0x%08x va=0x%08x pa=0x%08x\n", pc, va, pa);
            unmapped_warn_count_++;
        }
        return 0;
    }
    return *p;
}

void MemoryBus::write32(uint32_t va, uint32_t val, uint32_t pc) {
    uint32_t pa = 0;
    if (!translate(va, pa, true, pc)) {
        return;
    }
    uint32_t aligned_pa = pa & ~3u;
    if (is_mmio(aligned_pa)) {
        mmio_.write32(aligned_pa, val, pc);
        return;
    }
    if (!phys_write32_checked(aligned_pa, val)) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MEM W32 UNMAPPED] pc=0x%08x va=0x%08x pa=0x%08x val=0x%08x\n",
                        pc, va, pa, val);
            unmapped_warn_count_++;
        }
    }
}

void MemoryBus::write16(uint32_t va, uint16_t val, uint32_t pc) {
    uint32_t pa = 0;
    if (!translate(va, pa, true, pc)) {
        return;
    }
    uint32_t aligned_pa = pa & ~1u;
    if (is_mmio(aligned_pa)) {
        mmio_.write16(aligned_pa, val, pc);
        return;
    }
    uint8_t* p = ptr_for_phys(aligned_pa, 2);
    if (!p) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MEM W16 UNMAPPED] pc=0x%08x va=0x%08x pa=0x%08x val=0x%04x\n",
                        pc, va, pa, val);
            unmapped_warn_count_++;
        }
        return;
    }
    p[0] = static_cast<uint8_t>(val & 0xFFu);
    p[1] = static_cast<uint8_t>((val >> 8) & 0xFFu);
}

void MemoryBus::write8(uint32_t va, uint8_t val, uint32_t pc) {
    uint32_t pa = 0;
    if (!translate(va, pa, true, pc)) {
        return;
    }
    if (is_mmio(pa)) {
        mmio_.write8(pa, val, pc);
        return;
    }
    uint8_t* p = ptr_for_phys(pa, 1);
    if (!p) {
        if (unmapped_warn_count_ < 20) {
            std::printf("[MEM W8 UNMAPPED] pc=0x%08x va=0x%08x pa=0x%08x val=0x%02x\n",
                        pc, va, pa, val);
            unmapped_warn_count_++;
        }
        return;
    }
    *p = val;
}

std::string MemoryBus::read_cstring(uint32_t va, uint32_t max_len, uint32_t pc) {
    std::string out;
    out.reserve(64);
    for (uint32_t i = 0; i < max_len; ++i) {
        uint8_t ch = read8(va + i, pc);
        if (ch == 0) break;
        out.push_back(static_cast<char>(ch));
    }
    return out;
}
