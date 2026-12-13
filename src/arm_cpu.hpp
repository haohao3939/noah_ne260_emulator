#pragma once

#include "memory.hpp"

#include <array>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <functional>

enum class ArmMode : uint32_t {
    USR = 0x10,
    FIQ = 0x11,
    IRQ = 0x12,
    SVC = 0x13,
    ABT = 0x17,
    UND = 0x1B,
    SYS = 0x1F,
};

class ArmCpu {
public:
    using HookFn = std::function<bool(ArmCpu&)>;

    explicit ArmCpu(MemoryBus& mem);

    void reset(uint32_t entry_pc);
    void add_hook(uint32_t addr, HookFn fn);

    bool step();
    uint32_t run_steps(uint32_t max_count);
    void break_batch() { stop_batch_ = true; }
    void raise_irq();
    void raise_swi();
    void raise_undef();

    uint32_t pc() const { return r_[15]; }
    uint32_t cpsr() const { return cpsr_; }
    uint32_t reg(int idx) const { return r_[idx & 15]; }
    void set_reg(int idx, uint32_t val) { r_[idx & 15] = val; }
    uint64_t steps() const { return steps_; }

    bool halted() const { return halted_; }
    const char* halt_reason() const { return halt_reason_; }

    uint32_t cp15_ctrl() const { return cp15_ctrl_; }
    uint32_t cp15_ttbr() const { return cp15_ttbr_; }

    MemoryBus& mem() { return mem_; }
    void dump_regs() const;
    void dump_recent_pcs(FILE* out) const;
    uint32_t recent_pc(size_t i) const { return recent_pcs_[i & 31u]; }
    uint32_t recent_pc_pos() const { return recent_pc_pos_; }

    // Helper for HLE hooks: return from function (PC = LR, handle Thumb bit)
    void return_from_call() {
        uint32_t lr = r_[14];
        if (lr & 1u) {
            cpsr_ |= (1u << 5);
            r_[15] = lr & ~1u;
        } else {
            cpsr_ &= ~(1u << 5);
            r_[15] = lr & ~3u;
        }
    }

private:
    static constexpr uint32_t FLAG_N = 1u << 31;
    static constexpr uint32_t FLAG_Z = 1u << 30;
    static constexpr uint32_t FLAG_C = 1u << 29;
    static constexpr uint32_t FLAG_V = 1u << 28;
    static constexpr uint32_t FLAG_Q = 1u << 27;
    static constexpr uint32_t FLAG_I = 1u << 7;
    static constexpr uint32_t FLAG_F = 1u << 6;
    static constexpr uint32_t FLAG_T = 1u << 5;

    bool cond_passed(uint32_t cond) const;
    void switch_mode(uint32_t new_mode);
    uint32_t get_spsr() const;
    void set_spsr(uint32_t val);
    void set_cpsr_with_mode(uint32_t new_cpsr);
    uint32_t vector_base() const { return (cp15_ctrl_ & (1u << 13)) ? 0xFFFF0000u : 0x00000000u; }

    void exec_arm(uint32_t insn, uint32_t cur_pc);
    void exec_thumb(uint16_t insn, uint32_t cur_pc);

    // ARM helpers
    uint32_t arm_read_reg(uint32_t idx, uint32_t cur_pc, bool pc_plus_12 = false) const;
    uint32_t eval_shifter_operand(uint32_t insn, uint32_t cur_pc, bool& carry_out);
    void exec_data_proc(uint32_t insn, uint32_t cur_pc);
    void exec_multiply(uint32_t insn, uint32_t cur_pc);
    void exec_dsp_mul_or_q(uint32_t insn, uint32_t cur_pc);
    void exec_single_transfer(uint32_t insn, uint32_t cur_pc);
    void exec_halfword_transfer(uint32_t insn, uint32_t cur_pc);
    void exec_block_transfer(uint32_t insn, uint32_t cur_pc);
    void exec_coproc(uint32_t insn, uint32_t cur_pc);

    void set_nz(uint32_t val);
    void add_flags(uint32_t a, uint32_t b, uint32_t res);
    void adc_flags(uint32_t a, uint32_t b, uint32_t cin, uint32_t res);
    void sub_flags(uint32_t a, uint32_t b, uint32_t res);
    void sbc_flags(uint32_t a, uint32_t b, uint32_t cin, uint32_t res);

    MemoryBus& mem_;
    std::array<uint32_t, 16> r_{};
    uint32_t cpsr_ = 0xD3; // SVC, IRQ & FIQ disabled

    // Banked registers
    std::array<uint32_t, 7> usr_r8_14_{}; // r8..r14 for USR/SYS (indices 0..4 are r8..r12)
    std::array<uint32_t, 7> fiq_r8_14_{};
    uint32_t fiq_spsr_ = 0;

    uint32_t irq_r13_ = 0, irq_r14_ = 0, irq_spsr_ = 0;
    uint32_t svc_r13_ = 0, svc_r14_ = 0, svc_spsr_ = 0;
    uint32_t abt_r13_ = 0, abt_r14_ = 0, abt_spsr_ = 0;
    uint32_t und_r13_ = 0, und_r14_ = 0, und_spsr_ = 0;

    // CP15 registers
    uint32_t cp15_ctrl_ = 0x00050078u; // ARM926 reset value (MMU off)
    uint32_t cp15_ttbr_ = 0;
    uint32_t cp15_dacr_ = 0;
    uint32_t cp15_fsr_ = 0;
    uint32_t cp15_far_ = 0;
    uint32_t cp15_fcse_ = 0;
    uint32_t cp15_ctx_ = 0;

    static constexpr uint32_t kHookTableSize = 512u;
    static constexpr uint32_t kHookTableMask = kHookTableSize - 1u;
    struct HookSlot {
        uint32_t addr = 0xFFFFFFFFu;
        HookFn* fn = nullptr;
    };
    std::deque<HookFn> hook_storage_;
    std::array<HookSlot, kHookTableSize> hook_slots_{};
    std::array<uint64_t, 64> hook_sdram_pages_{};
    bool has_other_hooks_ = false;
    bool stop_batch_ = false;
    bool dispatch_hook(uint32_t cur_pc);
    uint32_t recent_pcs_[32]{};
    uint32_t recent_pc_pos_ = 0;
    uint64_t steps_ = 0;
    bool halted_ = false;
    const char* halt_reason_ = nullptr;
    uint32_t non_cp15_warns_ = 0;
};
