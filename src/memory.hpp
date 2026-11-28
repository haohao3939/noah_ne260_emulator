#pragma once

#include "mmio.hpp"

#include <cstdint>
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

    void set_mmu_enabled(bool enabled) { mmu_enabled_ = enabled; }
    bool mmu_enabled() const { return mmu_enabled_; }
    void set_ttbr(uint32_t ttbr) { ttbr_ = ttbr & 0xFFFFC000u; }
    uint32_t ttbr() const { return ttbr_; }

    bool translate(uint32_t va, uint32_t& pa, bool is_write, uint32_t pc);

    uint32_t read32(uint32_t va, uint32_t pc);
    uint16_t read16(uint32_t va, uint32_t pc);
    uint8_t read8(uint32_t va, uint32_t pc);

    void write32(uint32_t va, uint32_t val, uint32_t pc);
    void write16(uint32_t va, uint16_t val, uint32_t pc);
    void write8(uint32_t va, uint8_t val, uint32_t pc);

    // Physical direct accessors (for instruction fetch / page table walk / diagnostics)
    uint32_t phys_read32(uint32_t pa) const;
    bool phys_read32_checked(uint32_t pa, uint32_t& out) const;
    bool phys_write32_checked(uint32_t pa, uint32_t val);

    std::string read_cstring(uint32_t va, uint32_t max_len = 512, uint32_t pc = 0);

    bool had_fault() const { return faulted_; }
    void clear_fault() { faulted_ = false; }

private:
    uint8_t* ptr_for_phys(uint32_t pa, uint32_t size);
    const uint8_t* ptr_for_phys(uint32_t pa, uint32_t size) const;
    bool is_mmio(uint32_t pa) const {
        return pa >= MMIO_BASE && pa < (MMIO_BASE + MMIO_SIZE);
    }

    MmioBus& mmio_;
    std::vector<uint8_t> low_sram_;
    std::vector<uint8_t> sdram_;
    std::vector<uint8_t> iram_;

    bool mmu_enabled_ = false;
    uint32_t ttbr_ = 0;
    bool faulted_ = false;
    uint32_t unmapped_warn_count_ = 0;
};
