#include "mmio.hpp"

#include <cstdio>

MmioBus::MmioBus() {
    // Initialize Anyka IRQ status & mask registers
    regs_[0x20000014] = 0;
    regs_[0x20000018] = 0;
}

void MmioBus::register_read(uint32_t addr, ReadCallback cb) {
    read_cbs_[addr] = std::move(cb);
}

void MmioBus::register_write(uint32_t addr, WriteCallback cb) {
    write_cbs_[addr] = std::move(cb);
}

void MmioBus::set_irq_bit(uint32_t bit_mask) {
    regs_[0x20000014] |= bit_mask;
}

void MmioBus::clear_irq_bit(uint32_t bit_mask) {
    regs_[0x20000014] &= ~bit_mask;
}

bool MmioBus::has_pending_irq() const {
    auto it_s = regs_.find(0x20000014);
    auto it_m = regs_.find(0x20000018);
    uint32_t status = (it_s != regs_.end()) ? it_s->second : 0;
    uint32_t mask = (it_m != regs_.end()) ? it_m->second : 0;
    return (status & ~mask) != 0;
}

uint32_t MmioBus::read32(uint32_t addr, uint32_t pc) {
    uint32_t val = 0;
    auto cb_it = read_cbs_.find(addr);
    if (cb_it != read_cbs_.end()) {
        val = cb_it->second(addr, pc);
        regs_[addr] = val;
    } else if (addr == 0x20040034u) {
        val = 0x1u; // AK3610 hardware VDEC decode finished (bit 0 = 1, no error bits)
    } else {
        auto it = regs_.find(addr);
        if (it != regs_.end()) {
            val = it->second;
        }
    }

    auto& st = stats_[addr];
    st.reads++;
    st.last_val = val;

    if (trace_ && st.reads <= 8) {
        std::printf("[MMIO R32] pc=0x%08x addr=0x%08x -> 0x%08x\n", pc, addr, val);
    }

    if (poll_detect_enabled_) {
        if (addr == last_poll_addr_ && pc == last_poll_pc_ && val == last_poll_val_) {
            poll_repeat_count_++;
            if (poll_repeat_count_ == 5000 && !poll_detected_) {
                poll_detected_ = true;
                poll_pc_ = pc;
                poll_addr_ = addr;
                poll_val_ = val;
                std::printf("[MMIO POLL] pc=0x%08x stuck polling addr=0x%08x (val=0x%08x)\n",
                            pc, addr, val);
            }
        } else {
            last_poll_pc_ = pc;
            last_poll_addr_ = addr;
            last_poll_val_ = val;
            poll_repeat_count_ = 1;
        }
    }

    return val;
}

void MmioBus::write32(uint32_t addr, uint32_t val, uint32_t pc) {
    regs_[addr] = val;
    if (addr == 0x20000014u && (val & 0x00070000u) == 0u) {
        regs_[0x20000014u] &= ~0x00000200u;
    }
    auto& st = stats_[addr];
    st.writes++;
    st.last_val = val;

    if (trace_ && st.writes <= 8) {
        std::printf("[MMIO W32] pc=0x%08x addr=0x%08x <- 0x%08x\n", pc, addr, val);
    }

    // Reset poll counter on write activity
    poll_repeat_count_ = 0;

    if (addr == 0x20060000u && uart_cb_) {
        uart_cb_(static_cast<uint8_t>(val & 0xFFu));
    }

    auto cb_it = write_cbs_.find(addr);
    if (cb_it != write_cbs_.end()) {
        cb_it->second(addr, val, pc);
    }
}

uint16_t MmioBus::read16(uint32_t addr, uint32_t pc) {
    uint32_t aligned = addr & ~3u;
    uint32_t v = read32(aligned, pc);
    return static_cast<uint16_t>((v >> ((addr & 2u) * 8u)) & 0xFFFFu);
}

void MmioBus::write16(uint32_t addr, uint16_t val, uint32_t pc) {
    uint32_t aligned = addr & ~3u;
    uint32_t shift = (addr & 2u) * 8u;
    uint32_t cur = regs_[aligned];
    uint32_t next = (cur & ~(0xFFFFu << shift)) | (static_cast<uint32_t>(val) << shift);
    write32(aligned, next, pc);
}

uint8_t MmioBus::read8(uint32_t addr, uint32_t pc) {
    uint32_t aligned = addr & ~3u;
    uint32_t v = read32(aligned, pc);
    return static_cast<uint8_t>((v >> ((addr & 3u) * 8u)) & 0xFFu);
}

void MmioBus::write8(uint32_t addr, uint8_t val, uint32_t pc) {
    uint32_t aligned = addr & ~3u;
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t cur = regs_[aligned];
    uint32_t next = (cur & ~(0xFFu << shift)) | (static_cast<uint32_t>(val) << shift);
    write32(aligned, next, pc);
}
