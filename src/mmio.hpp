#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

struct MmioAccessStat {
    uint64_t reads = 0;
    uint64_t writes = 0;
    uint32_t last_val = 0;
};

class MmioBus {
public:
    using ReadCallback = std::function<uint32_t(uint32_t addr, uint32_t pc)>;
    using WriteCallback = std::function<void(uint32_t addr, uint32_t val, uint32_t pc)>;

    MmioBus();

    void set_trace(bool enabled) { trace_ = enabled; }
    void set_poll_detect(bool enabled) { poll_detect_enabled_ = enabled; }
    void set_uart_capture(std::function<void(uint8_t)> cb) { uart_cb_ = std::move(cb); }

    void register_read(uint32_t addr, ReadCallback cb);
    void register_write(uint32_t addr, WriteCallback cb);

    uint32_t read32(uint32_t addr, uint32_t pc);
    void write32(uint32_t addr, uint32_t val, uint32_t pc);

    uint16_t read16(uint32_t addr, uint32_t pc);
    void write16(uint32_t addr, uint16_t val, uint32_t pc);

    uint8_t read8(uint32_t addr, uint32_t pc);
    void write8(uint32_t addr, uint8_t val, uint32_t pc);

    bool poll_loop_detected() const { return poll_detected_; }
    uint32_t poll_pc() const { return poll_pc_; }
    uint32_t poll_addr() const { return poll_addr_; }
    uint32_t poll_val() const { return poll_val_; }

    // IRQ controller helpers (0x20000014 status, 0x20000018 mask)
    void set_irq_bit(uint32_t bit_mask);
    void clear_irq_bit(uint32_t bit_mask);
    inline bool has_pending_irq() const { return (irq_status_ & ~irq_mask_) != 0u; }

    const std::unordered_map<uint32_t, MmioAccessStat>& stats() const { return stats_; }

private:
    std::unordered_map<uint32_t, uint32_t> regs_;
    std::unordered_map<uint32_t, ReadCallback> read_cbs_;
    std::unordered_map<uint32_t, WriteCallback> write_cbs_;
    std::unordered_map<uint32_t, MmioAccessStat> stats_;
    std::function<void(uint8_t)> uart_cb_;

    bool trace_ = false;
    bool poll_detect_enabled_ = true;

    uint32_t irq_status_ = 0;
    uint32_t irq_mask_ = 0;

    // Poll-loop detector
    uint32_t last_poll_pc_ = 0;
    uint32_t last_poll_addr_ = 0;
    uint32_t last_poll_val_ = 0;
    uint64_t poll_repeat_count_ = 0;
    bool poll_detected_ = false;
    uint32_t poll_pc_ = 0;
    uint32_t poll_addr_ = 0;
    uint32_t poll_val_ = 0;
};
