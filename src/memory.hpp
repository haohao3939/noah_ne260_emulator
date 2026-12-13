#pragma once

#include "mmio.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

class MemoryBus {
public:
    static constexpr uint32_t LOW_SRAM_BASE = 0x00000000u;
    static constexpr uint32_t LOW_SRAM_SIZE = 64u * 1024u;

    static constexpr uint32_t MMIO_BASE = 0x20000000u;
    static constexpr uint32_t MMIO_SIZE = 0x01000000u;

    static constexpr uint32_t SDRAM_BASE = 0x30000000u;
    static constexpr uint32_t SDRAM_SIZE = 16u * 1024u * 1024u;

    static constexpr uint32_t IRAM_BASE = 0x40000000u;
    static constexpr uint32_t IRAM_SIZE = 256u * 1024u;

    explicit MemoryBus(MmioBus& mmio);

    bool load_binary(const std::wstring& path, uint32_t phys_addr, bool mirror_low_vectors = true);

    void set_mmu_enabled(bool enabled) {
        if (mmu_enabled_ != enabled) {
            mmu_enabled_ = enabled;
            flush_tlb();
        }
    }
    bool mmu_enabled() const { return mmu_enabled_; }
    void set_ttbr(uint32_t ttbr) {
        uint32_t aligned = ttbr & 0xFFFFC000u;
        if (ttbr_ != aligned) {
            ttbr_ = aligned;
            flush_tlb();
        }
    }
    uint32_t ttbr() const { return ttbr_; }
    void flush_tlb();
    inline uint32_t tlb_gen() const { return tlb_gen_; }
    inline const uint8_t* fast_page_ptr(uint32_t page) const {
        const TlbEntry& e = tlb_[page & kTlbMask];
        return (e.tag == page) ? e.host_page : nullptr;
    }

    bool translate(uint32_t va, uint32_t& pa, bool is_write, uint32_t pc);

    inline uint32_t read32(uint32_t va, uint32_t pc) {
        uint32_t page = va >> 12;
        const TlbEntry& e = tlb_[page & kTlbMask];
        if (e.tag == page) {
            uint32_t v;
            std::memcpy(&v, e.host_page + (va & 0xFFCu), 4);
            return v;
        }
        return read32_slow(va, pc);
    }
    inline uint16_t read16(uint32_t va, uint32_t pc) {
        uint32_t page = va >> 12;
        const TlbEntry& e = tlb_[page & kTlbMask];
        if (e.tag == page) {
            uint16_t v;
            std::memcpy(&v, e.host_page + (va & 0xFFEu), 2);
            return v;
        }
        return read16_slow(va, pc);
    }
    inline uint8_t read8(uint32_t va, uint32_t pc) {
        uint32_t page = va >> 12;
        const TlbEntry& e = tlb_[page & kTlbMask];
        if (e.tag == page) {
            return e.host_page[va & 0xFFFu];
        }
        return read8_slow(va, pc);
    }

    inline void write32(uint32_t va, uint32_t val, uint32_t pc) {
        uint32_t page = va >> 12;
        const TlbEntry& e = tlb_[page & kTlbMask];
        if (e.tag == page) {
            std::memcpy(e.host_page + (va & 0xFFCu), &val, 4);
            return;
        }
        write32_slow(va, val, pc);
    }
    inline void write16(uint32_t va, uint16_t val, uint32_t pc) {
        uint32_t page = va >> 12;
        const TlbEntry& e = tlb_[page & kTlbMask];
        if (e.tag == page) {
            std::memcpy(e.host_page + (va & 0xFFEu), &val, 2);
            return;
        }
        write16_slow(va, val, pc);
    }
    inline void write8(uint32_t va, uint8_t val, uint32_t pc) {
        uint32_t page = va >> 12;
        const TlbEntry& e = tlb_[page & kTlbMask];
        if (e.tag == page) {
            e.host_page[va & 0xFFFu] = val;
            return;
        }
        write8_slow(va, val, pc);
    }

    // Physical direct accessors (for instruction fetch / page table walk / diagnostics)
    uint32_t phys_read32(uint32_t pa) const;
    bool phys_read32_checked(uint32_t pa, uint32_t& out) const;
    bool phys_write32_checked(uint32_t pa, uint32_t val);

    void write_bytes(uint32_t dst_va, const uint8_t* src, uint32_t len, uint32_t pc);
    void read_bytes(uint32_t src_va, uint8_t* dst, uint32_t len, uint32_t pc);
    void fill_bytes(uint32_t dst_va, uint8_t val, uint32_t len, uint32_t pc);
    void copy_bytes(uint32_t dst_va, uint32_t src_va, uint32_t len, uint32_t pc);
    int32_t compare_bytes(uint32_t a_va, uint32_t b_va, uint32_t len, uint32_t pc);

    std::string read_cstring(uint32_t va, uint32_t max_len = 512, uint32_t pc = 0);

    bool had_fault() const { return faulted_; }
    void clear_fault() { faulted_ = false; }

private:
    static constexpr uint32_t kTlbEntries = 4096u;
    static constexpr uint32_t kTlbMask = kTlbEntries - 1u;
    struct TlbEntry {
        uint32_t tag = 0xFFFFFFFFu;
        uint8_t* host_page = nullptr;
    };

    bool translate_internal(uint32_t va, uint32_t& pa, bool is_write, uint32_t pc, bool& cacheable_4k);
    bool translate_with_tlb(uint32_t va, uint32_t& pa, bool is_write, uint32_t pc);

    uint32_t read32_slow(uint32_t va, uint32_t pc);
    uint16_t read16_slow(uint32_t va, uint32_t pc);
    uint8_t read8_slow(uint32_t va, uint32_t pc);
    void write32_slow(uint32_t va, uint32_t val, uint32_t pc);
    void write16_slow(uint32_t va, uint16_t val, uint32_t pc);
    void write8_slow(uint32_t va, uint8_t val, uint32_t pc);

    uint8_t* ptr_for_phys(uint32_t pa, uint32_t size);
    const uint8_t* ptr_for_phys(uint32_t pa, uint32_t size) const;
    bool is_mmio(uint32_t pa) const {
        return pa >= MMIO_BASE && pa < (MMIO_BASE + MMIO_SIZE);
    }

    MmioBus& mmio_;
    std::vector<uint8_t> low_sram_;
    std::vector<uint8_t> sdram_;
    std::vector<uint8_t> iram_;
    std::array<TlbEntry, kTlbEntries> tlb_{};
    uint32_t tlb_gen_ = 1;

    bool mmu_enabled_ = false;
    uint32_t ttbr_ = 0;
    bool faulted_ = false;
    uint32_t unmapped_warn_count_ = 0;
};
