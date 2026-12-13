#include "arm_cpu.hpp"

#include <bit>
#include <cstdio>
#include <cstring>

static inline uint32_t rotr32(uint32_t v, uint32_t n) {
    n &= 31u;
    return n == 0 ? v : ((v >> n) | (v << (32u - n)));
}

static inline int32_t sign_extend(uint32_t v, int bits) {
    uint32_t m = 1u << (bits - 1);
    return static_cast<int32_t>((v ^ m) - m);
}

ArmCpu::ArmCpu(MemoryBus& mem) : mem_(mem) {
    reset(0x30000000u);
}

void ArmCpu::reset(uint32_t entry_pc) {
    r_.fill(0);
    usr_r8_14_.fill(0);
    fiq_r8_14_.fill(0);
    fiq_spsr_ = 0;
    irq_r13_ = irq_r14_ = irq_spsr_ = 0;
    svc_r13_ = svc_r14_ = svc_spsr_ = 0;
    abt_r13_ = abt_r14_ = abt_spsr_ = 0;
    und_r13_ = und_r14_ = und_spsr_ = 0;

    cpsr_ = 0xD3u; // SVC mode, I=1, F=1, T=0
    r_[15] = entry_pc;

    cp15_ctrl_ = 0x00050078u;
    cp15_ttbr_ = 0;
    cp15_dacr_ = 0;
    cp15_fsr_ = 0;
    cp15_far_ = 0;
    cp15_fcse_ = 0;
    cp15_ctx_ = 0;
    mem_.set_mmu_enabled(false);
    mem_.set_ttbr(0);

    steps_ = 0;
    recent_pc_pos_ = 0;
    for (uint32_t& p : recent_pcs_) p = 0;
    halted_ = false;
    halt_reason_ = nullptr;
}

void ArmCpu::add_hook(uint32_t addr, HookFn fn) {
    uint32_t idx = (((addr >> 1) * 2654435761u) >> 23) & kHookTableMask;
    while (hook_slots_[idx].fn != nullptr) {
        if (hook_slots_[idx].addr == addr) {
            *hook_slots_[idx].fn = std::move(fn);
            return;
        }
        idx = (idx + 1u) & kHookTableMask;
    }
    hook_storage_.push_back(std::move(fn));
    hook_slots_[idx] = {addr, &hook_storage_.back()};

    uint32_t off = addr - 0x30000000u;
    if (off < 0x01000000u) {
        uint32_t page = off >> 12;
        hook_sdram_pages_[page >> 6] |= (1ull << (page & 63u));
    } else {
        has_other_hooks_ = true;
    }
}

bool ArmCpu::dispatch_hook(uint32_t cur_pc) {
    uint32_t idx = (((cur_pc >> 1) * 2654435761u) >> 23) & kHookTableMask;
    while (hook_slots_[idx].fn != nullptr) {
        if (hook_slots_[idx].addr == cur_pc) {
            return (*hook_slots_[idx].fn)(*this);
        }
        idx = (idx + 1u) & kHookTableMask;
    }
    return false;
}

bool ArmCpu::cond_passed(uint32_t cond) const {
    bool N = (cpsr_ & FLAG_N) != 0;
    bool Z = (cpsr_ & FLAG_Z) != 0;
    bool C = (cpsr_ & FLAG_C) != 0;
    bool V = (cpsr_ & FLAG_V) != 0;
    switch (cond) {
        case 0x0: return Z;                  // EQ
        case 0x1: return !Z;                 // NE
        case 0x2: return C;                  // CS/HS
        case 0x3: return !C;                 // CC/LO
        case 0x4: return N;                  // MI
        case 0x5: return !N;                 // PL
        case 0x6: return V;                  // VS
        case 0x7: return !V;                 // VC
        case 0x8: return C && !Z;            // HI
        case 0x9: return !C || Z;            // LS
        case 0xA: return N == V;             // GE
        case 0xB: return N != V;             // LT
        case 0xC: return !Z && (N == V);     // GT
        case 0xD: return Z || (N != V);      // LE
        case 0xE: return true;               // AL
        default:  return true;               // NV / unconditional
    }
}

void ArmCpu::switch_mode(uint32_t new_mode) {
    uint32_t old_mode = cpsr_ & 0x1Fu;
    if (old_mode == new_mode) {
        return;
    }

    // Save old banked registers
    if (old_mode == static_cast<uint32_t>(ArmMode::FIQ)) {
        for (int i = 0; i < 7; ++i) fiq_r8_14_[i] = r_[8 + i];
    } else {
        for (int i = 0; i < 5; ++i) usr_r8_14_[i] = r_[8 + i];
        switch (old_mode) {
            case static_cast<uint32_t>(ArmMode::USR):
            case static_cast<uint32_t>(ArmMode::SYS):
                usr_r8_14_[5] = r_[13];
                usr_r8_14_[6] = r_[14];
                break;
            case static_cast<uint32_t>(ArmMode::IRQ):
                irq_r13_ = r_[13];
                irq_r14_ = r_[14];
                break;
            case static_cast<uint32_t>(ArmMode::SVC):
                svc_r13_ = r_[13];
                svc_r14_ = r_[14];
                break;
            case static_cast<uint32_t>(ArmMode::ABT):
                abt_r13_ = r_[13];
                abt_r14_ = r_[14];
                break;
            case static_cast<uint32_t>(ArmMode::UND):
                und_r13_ = r_[13];
                und_r14_ = r_[14];
                break;
            default:
                break;
        }
    }

    // Load new banked registers
    if (new_mode == static_cast<uint32_t>(ArmMode::FIQ)) {
        for (int i = 0; i < 7; ++i) r_[8 + i] = fiq_r8_14_[i];
    } else {
        for (int i = 0; i < 5; ++i) r_[8 + i] = usr_r8_14_[i];
        switch (new_mode) {
            case static_cast<uint32_t>(ArmMode::USR):
            case static_cast<uint32_t>(ArmMode::SYS):
                r_[13] = usr_r8_14_[5];
                r_[14] = usr_r8_14_[6];
                break;
            case static_cast<uint32_t>(ArmMode::IRQ):
                r_[13] = irq_r13_;
                r_[14] = irq_r14_;
                break;
            case static_cast<uint32_t>(ArmMode::SVC):
                r_[13] = svc_r13_;
                r_[14] = svc_r14_;
                break;
            case static_cast<uint32_t>(ArmMode::ABT):
                r_[13] = abt_r13_;
                r_[14] = abt_r14_;
                break;
            case static_cast<uint32_t>(ArmMode::UND):
                r_[13] = und_r13_;
                r_[14] = und_r14_;
                break;
            default:
                break;
        }
    }

    cpsr_ = (cpsr_ & ~0x1Fu) | (new_mode & 0x1Fu);
}

uint32_t ArmCpu::get_spsr() const {
    switch (cpsr_ & 0x1Fu) {
        case static_cast<uint32_t>(ArmMode::FIQ): return fiq_spsr_;
        case static_cast<uint32_t>(ArmMode::IRQ): return irq_spsr_;
        case static_cast<uint32_t>(ArmMode::SVC): return svc_spsr_;
        case static_cast<uint32_t>(ArmMode::ABT): return abt_spsr_;
        case static_cast<uint32_t>(ArmMode::UND): return und_spsr_;
        default: return cpsr_;
    }
}

void ArmCpu::set_spsr(uint32_t val) {
    switch (cpsr_ & 0x1Fu) {
        case static_cast<uint32_t>(ArmMode::FIQ): fiq_spsr_ = val; break;
        case static_cast<uint32_t>(ArmMode::IRQ): irq_spsr_ = val; break;
        case static_cast<uint32_t>(ArmMode::SVC): svc_spsr_ = val; break;
        case static_cast<uint32_t>(ArmMode::ABT): abt_spsr_ = val; break;
        case static_cast<uint32_t>(ArmMode::UND): und_spsr_ = val; break;
        default: break;
    }
}

void ArmCpu::set_cpsr_with_mode(uint32_t new_cpsr) {
    uint32_t new_mode = new_cpsr & 0x1Fu;
    switch_mode(new_mode);
    cpsr_ = new_cpsr;
}

void ArmCpu::raise_irq() {
    if (cpsr_ & FLAG_I) {
        return;
    }
    uint32_t saved_cpsr = cpsr_;
    uint32_t ret_addr = r_[15] + 4u;
    switch_mode(static_cast<uint32_t>(ArmMode::IRQ));
    irq_spsr_ = saved_cpsr;
    r_[14] = ret_addr;
    cpsr_ = (cpsr_ & ~FLAG_T) | FLAG_I;
    r_[15] = vector_base() + 0x18u;
}

void ArmCpu::raise_swi() {
    uint32_t saved_cpsr = cpsr_;
    uint32_t ret_addr = (cpsr_ & FLAG_T) ? (r_[15] + 2u) : (r_[15] + 4u);
    switch_mode(static_cast<uint32_t>(ArmMode::SVC));
    svc_spsr_ = saved_cpsr;
    r_[14] = ret_addr;
    cpsr_ = (cpsr_ & ~FLAG_T) | FLAG_I;
    r_[15] = vector_base() + 0x08u;
}

void ArmCpu::raise_undef() {
    uint32_t saved_cpsr = cpsr_;
    uint32_t ret_addr = (cpsr_ & FLAG_T) ? (r_[15] + 2u) : (r_[15] + 4u);
    switch_mode(static_cast<uint32_t>(ArmMode::UND));
    und_spsr_ = saved_cpsr;
    r_[14] = ret_addr;
    cpsr_ = (cpsr_ & ~FLAG_T) | FLAG_I;
    r_[15] = vector_base() + 0x04u;
}

bool ArmCpu::step() {
    if (halted_) {
        return false;
    }

    uint32_t cur_pc = r_[15];
    recent_pcs_[recent_pc_pos_++ & 31u] = cur_pc;

    uint32_t off = cur_pc - 0x30000000u;
    if (off < 0x01000000u) {
        uint32_t page = off >> 12;
        if (__builtin_expect((hook_sdram_pages_[page >> 6] >> (page & 63u)) & 1ull, 0)) {
            if (dispatch_hook(cur_pc)) {
                steps_++;
                return !halted_;
            }
        }
    } else if (__builtin_expect(has_other_hooks_, 0)) {
        if (dispatch_hook(cur_pc)) {
            steps_++;
            return !halted_;
        }
    }

    if (cpsr_ & FLAG_T) {
        uint16_t insn = mem_.read16(cur_pc, cur_pc);
        if (__builtin_expect(mem_.had_fault(), 0)) {
            halted_ = true;
            halt_reason_ = "Instruction fetch fault (Thumb)";
            return false;
        }
        r_[15] = cur_pc + 2u;
        exec_thumb(insn, cur_pc);
    } else {
        uint32_t insn = mem_.read32(cur_pc, cur_pc);
        if (__builtin_expect(mem_.had_fault(), 0)) {
            halted_ = true;
            halt_reason_ = "Instruction fetch fault (ARM)";
            return false;
        }
        r_[15] = cur_pc + 4u;
        exec_arm(insn, cur_pc);
    }

    steps_++;
    return !halted_;
}

uint32_t ArmCpu::run_steps(uint32_t max_count) {
    stop_batch_ = false;
    const bool start_mmu = mem_.mmu_enabled();
    uint32_t executed = 0;
    uint32_t code_tag = 0xFFFFFFFFu;
    uint32_t code_gen = 0;
    const uint8_t* code_page = nullptr;

    while (executed < max_count && !halted_ && !stop_batch_) {
        uint32_t cur_pc = r_[15];
        recent_pcs_[recent_pc_pos_++ & 31u] = cur_pc;

        uint32_t off = cur_pc - 0x30000000u;
        if (off < 0x01000000u) {
            uint32_t page = off >> 12;
            if (__builtin_expect((hook_sdram_pages_[page >> 6] >> (page & 63u)) & 1ull, 0)) {
                if (dispatch_hook(cur_pc)) {
                    steps_++;
                    executed++;
                    if (mem_.mmu_enabled() != start_mmu) break;
                    continue;
                }
            }
        } else if (__builtin_expect(has_other_hooks_, 0)) {
            if (dispatch_hook(cur_pc)) {
                steps_++;
                executed++;
                if (mem_.mmu_enabled() != start_mmu) break;
                continue;
            }
        }

        if (cpsr_ & FLAG_T) {
            uint16_t insn = mem_.read16(cur_pc, cur_pc);
            if (__builtin_expect(mem_.had_fault(), 0)) {
                halted_ = true;
                halt_reason_ = "Instruction fetch fault (Thumb)";
                break;
            }
            r_[15] = cur_pc + 2u;
            exec_thumb(insn, cur_pc);
        } else {
            uint32_t page = cur_pc >> 12;
            uint32_t insn;
            if (page == code_tag && mem_.tlb_gen() == code_gen) {
                std::memcpy(&insn, code_page + (cur_pc & 0xFFCu), 4);
            } else {
                insn = mem_.read32(cur_pc, cur_pc);
                if (__builtin_expect(mem_.had_fault(), 0)) {
                    halted_ = true;
                    halt_reason_ = "Instruction fetch fault (ARM)";
                    break;
                }
                code_page = mem_.fast_page_ptr(page);
                if (code_page) {
                    code_tag = page;
                    code_gen = mem_.tlb_gen();
                }
            }
            r_[15] = cur_pc + 4u;
            exec_arm(insn, cur_pc);
        }

        steps_++;
        executed++;
        if (__builtin_expect(mem_.mmu_enabled() != start_mmu, 0)) {
            break;
        }
    }

    return executed;
}

uint32_t ArmCpu::arm_read_reg(uint32_t idx, uint32_t cur_pc, bool pc_plus_12) const {
    idx &= 15u;
    if (idx == 15u) {
        return cur_pc + (pc_plus_12 ? 12u : 8u);
    }
    return r_[idx];
}

void ArmCpu::set_nz(uint32_t val) {
    cpsr_ &= ~(FLAG_N | FLAG_Z);
    if (val & 0x80000000u) cpsr_ |= FLAG_N;
    if (val == 0) cpsr_ |= FLAG_Z;
}

void ArmCpu::add_flags(uint32_t a, uint32_t b, uint32_t res) {
    set_nz(res);
    cpsr_ &= ~(FLAG_C | FLAG_V);
    if (res < a) cpsr_ |= FLAG_C;
    if (((a ^ ~b) & (a ^ res)) >> 31) cpsr_ |= FLAG_V;
}

void ArmCpu::adc_flags(uint32_t a, uint32_t b, uint32_t cin, uint32_t res) {
    uint64_t full = static_cast<uint64_t>(a) + static_cast<uint64_t>(b) + cin;
    set_nz(res);
    cpsr_ &= ~(FLAG_C | FLAG_V);
    if (full >> 32) cpsr_ |= FLAG_C;
    if (((a ^ ~b) & (a ^ res)) >> 31) cpsr_ |= FLAG_V;
}

void ArmCpu::sub_flags(uint32_t a, uint32_t b, uint32_t res) {
    set_nz(res);
    cpsr_ &= ~(FLAG_C | FLAG_V);
    if (a >= b) cpsr_ |= FLAG_C;
    if (((a ^ b) & (a ^ res)) >> 31) cpsr_ |= FLAG_V;
}

void ArmCpu::sbc_flags(uint32_t a, uint32_t b, uint32_t cin, uint32_t res) {
    uint64_t full = static_cast<uint64_t>(a) - static_cast<uint64_t>(b) - (1u - cin);
    set_nz(res);
    cpsr_ &= ~(FLAG_C | FLAG_V);
    if ((full >> 32) == 0) cpsr_ |= FLAG_C;
    if (((a ^ b) & (a ^ res)) >> 31) cpsr_ |= FLAG_V;
}

uint32_t ArmCpu::eval_shifter_operand(uint32_t insn, uint32_t cur_pc, bool& carry_out) {
    carry_out = (cpsr_ & FLAG_C) != 0;
    if ((insn & 0x02000F00u) == 0x02000000u) {
        return insn & 0xFFu;
    }
    if ((insn & 0x02000FF0u) == 0u) {
        return arm_read_reg(insn & 0xFu, cur_pc);
    }
    if (insn & (1u << 25)) {
        uint32_t imm8 = insn & 0xFFu;
        uint32_t rot = ((insn >> 8) & 0xFu) * 2u;
        uint32_t val = rotr32(imm8, rot);
        if (rot != 0) {
            carry_out = (val >> 31) != 0;
        }
        return val;
    }

    uint32_t rm_idx = insn & 0xFu;
    uint32_t shift_type = (insn >> 5) & 3u;
    bool reg_shift = (insn & (1u << 4)) != 0;

    uint32_t rm = arm_read_reg(rm_idx, cur_pc, reg_shift);
    uint32_t amount = 0;
    if (reg_shift) {
        uint32_t rs_idx = (insn >> 8) & 0xFu;
        amount = r_[rs_idx] & 0xFFu;
        if (amount == 0) {
            return rm;
        }
        switch (shift_type) {
            case 0: // LSL
                if (amount < 32u) {
                    carry_out = ((rm >> (32u - amount)) & 1u) != 0;
                    return rm << amount;
                } else if (amount == 32u) {
                    carry_out = (rm & 1u) != 0;
                    return 0;
                } else {
                    carry_out = false;
                    return 0;
                }
            case 1: // LSR
                if (amount < 32u) {
                    carry_out = ((rm >> (amount - 1u)) & 1u) != 0;
                    return rm >> amount;
                } else if (amount == 32u) {
                    carry_out = (rm >> 31) != 0;
                    return 0;
                } else {
                    carry_out = false;
                    return 0;
                }
            case 2: // ASR
                if (amount < 32u) {
                    carry_out = ((rm >> (amount - 1u)) & 1u) != 0;
                    return static_cast<uint32_t>(static_cast<int32_t>(rm) >> amount);
                } else {
                    carry_out = (rm >> 31) != 0;
                    return carry_out ? 0xFFFFFFFFu : 0u;
                }
            case 3: // ROR
            default: {
                uint32_t eff = amount & 31u;
                if (eff == 0) {
                    carry_out = (rm >> 31) != 0;
                    return rm;
                }
                uint32_t res = rotr32(rm, eff);
                carry_out = (res >> 31) != 0;
                return res;
            }
        }
    } else {
        amount = (insn >> 7) & 0x1Fu;
        switch (shift_type) {
            case 0: // LSL
                if (amount == 0) {
                    return rm;
                }
                carry_out = ((rm >> (32u - amount)) & 1u) != 0;
                return rm << amount;
            case 1: // LSR
                if (amount == 0) {
                    carry_out = (rm >> 31) != 0;
                    return 0;
                }
                carry_out = ((rm >> (amount - 1u)) & 1u) != 0;
                return rm >> amount;
            case 2: // ASR
                if (amount == 0) {
                    carry_out = (rm >> 31) != 0;
                    return carry_out ? 0xFFFFFFFFu : 0u;
                }
                carry_out = ((rm >> (amount - 1u)) & 1u) != 0;
                return static_cast<uint32_t>(static_cast<int32_t>(rm) >> amount);
            case 3: // ROR / RRX
            default:
                if (amount == 0) {
                    // RRX
                    uint32_t old_c = (cpsr_ & FLAG_C) ? 1u : 0u;
                    carry_out = (rm & 1u) != 0;
                    return (old_c << 31) | (rm >> 1);
                }
                carry_out = ((rm >> (amount - 1u)) & 1u) != 0;
                return rotr32(rm, amount);
        }
    }
}

void ArmCpu::exec_arm(uint32_t insn, uint32_t cur_pc) {
    uint32_t cond = insn >> 28;
    if (__builtin_expect(cond != 0xEu, 0)) {
        // Unconditional BLX imm (0xFAxxxxxx / 0xFBxxxxxx)
        if (cond == 0xFu) {
            if ((insn & 0x0E000000u) == 0x0A000000u) {
                int32_t off = sign_extend(insn & 0x00FFFFFFu, 24) << 2;
                uint32_t h = ((insn >> 24) & 1u) << 1;
                r_[14] = cur_pc + 4u;
                cpsr_ |= FLAG_T;
                r_[15] = static_cast<uint32_t>(static_cast<int32_t>(cur_pc + 8u) + off + static_cast<int32_t>(h));
                return;
            }
            // PLD or other unconditional hint -> NOP
            return;
        }

        if (!cond_passed(cond)) {
            return;
        }
    }

    uint32_t bits27_25 = (insn >> 25) & 7u;

    switch (bits27_25) {
        case 0: {
            if (__builtin_expect((insn & 0x90u) != 0x90u && (insn & 0x01900000u) != 0x01000000u, 1)) {
                exec_data_proc(insn, cur_pc);
                return;
            }
            // Data processing / Misc / Multiply / Halfword
            if ((insn & 0x0FFFFFF0u) == 0x012FFF10u) {
                // BX Rm
                uint32_t rm = arm_read_reg(insn & 0xFu, cur_pc);
                if (rm & 1u) {
                    cpsr_ |= FLAG_T;
                    r_[15] = rm & ~1u;
                } else {
                    cpsr_ &= ~FLAG_T;
                    r_[15] = rm & ~3u;
                }
                return;
            }
            if ((insn & 0x0FFFFFF0u) == 0x012FFF30u) {
                // BLX Rm
                uint32_t rm = arm_read_reg(insn & 0xFu, cur_pc);
                r_[14] = cur_pc + 4u;
                if (rm & 1u) {
                    cpsr_ |= FLAG_T;
                    r_[15] = rm & ~1u;
                } else {
                    cpsr_ &= ~FLAG_T;
                    r_[15] = rm & ~3u;
                }
                return;
            }
            if ((insn & 0x0FFF0FF0u) == 0x016F0F10u) {
                // CLZ Rd, Rm
                uint32_t rm = arm_read_reg(insn & 0xFu, cur_pc);
                uint32_t rd = (insn >> 12) & 0xFu;
                r_[rd] = static_cast<uint32_t>(std::countl_zero(rm));
                return;
            }
            if ((insn & 0x0FB00FF0u) == 0x01000090u) {
                // SWP / SWPB
                uint32_t rn = (insn >> 16) & 0xFu;
                uint32_t rd = (insn >> 12) & 0xFu;
                uint32_t rm = insn & 0xFu;
                uint32_t addr = arm_read_reg(rn, cur_pc);
                uint32_t val_rm = arm_read_reg(rm, cur_pc);
                if (insn & (1u << 22)) {
                    uint8_t oldv = mem_.read8(addr, cur_pc);
                    mem_.write8(addr, static_cast<uint8_t>(val_rm & 0xFFu), cur_pc);
                    r_[rd] = oldv;
                } else {
                    uint32_t oldv = rotr32(mem_.read32(addr, cur_pc), (addr & 3u) * 8u);
                    mem_.write32(addr, val_rm, cur_pc);
                    r_[rd] = oldv;
                }
                return;
            }
            if ((insn & 0x0F0000F0u) == 0x00000090u && ((insn >> 24) & 1u) == 0) {
                // Multiply / Multiply-Long
                exec_multiply(insn, cur_pc);
                return;
            }
            if ((insn & 0x0E000090u) == 0x00000090u && ((insn & 0x60u) != 0)) {
                // Halfword / Signed / Doubleword transfer
                exec_halfword_transfer(insn, cur_pc);
                return;
            }
            // QADD/QSUB/QDADD/QDSUB or SMULxy/SMLAxy/SMLAWy/SMULWy/SMLALxy
            if ((insn & 0x0F9000F0u) == 0x01000050u ||
                ((insn & 0x0F900090u) == 0x01000080u)) {
                exec_dsp_mul_or_q(insn, cur_pc);
                return;
            }
            exec_data_proc(insn, cur_pc);
            return;
        }
        case 1:
            exec_data_proc(insn, cur_pc);
            return;
        case 2:
        case 3:
            if (bits27_25 == 3 && (insn & (1u << 4))) {
                // Undefined / media instruction
                std::printf("[CPU UNDEF] step=%llu pc=0x%08x instr=0x%08x\n",
                            static_cast<unsigned long long>(steps_), cur_pc, insn);
                raise_undef();
                return;
            }
            exec_single_transfer(insn, cur_pc);
            return;
        case 4:
            exec_block_transfer(insn, cur_pc);
            return;
        case 5: {
            // B / BL
            int32_t off = sign_extend(insn & 0x00FFFFFFu, 24) << 2;
            if (insn & (1u << 24)) {
                r_[14] = cur_pc + 4u;
            }
            r_[15] = static_cast<uint32_t>(static_cast<int32_t>(cur_pc + 8u) + off);
            return;
        }
        case 6:
            // LDC / STC (coprocessor load/store) - ignore
            return;
        case 7:
            if (insn & (1u << 24)) {
                // SWI
                raise_swi();
                return;
            }
            exec_coproc(insn, cur_pc);
            return;
    }
}

void ArmCpu::exec_data_proc(uint32_t insn, uint32_t cur_pc) {
    uint32_t opcode = (insn >> 21) & 0xFu;
    bool S = (insn & (1u << 20)) != 0;
    uint32_t rn_idx = (insn >> 16) & 0xFu;
    uint32_t rd_idx = (insn >> 12) & 0xFu;

    // Handle MRS / MSR (when S == 0 and opcode in {8,9,10,11} and bit 25==0 or MSR imm)
    if (__builtin_expect(!S && (opcode >= 8 && opcode <= 11), 0)) {
        if ((insn & 0x0FBF0FFFu) == 0x010F0000u) {
            // MRS Rd, CPSR/SPSR
            r_[rd_idx] = (insn & (1u << 22)) ? get_spsr() : cpsr_;
            return;
        }
        if ((insn & 0x0FB0FFF0u) == 0x0120F000u || ((insn & (1u << 25)) && (insn & 0x0FB0F000u) == 0x0320F000u)) {
            // MSR
            uint32_t val = 0;
            if (insn & (1u << 25)) {
                uint32_t imm8 = insn & 0xFFu;
                uint32_t rot = ((insn >> 8) & 0xFu) * 2u;
                val = rotr32(imm8, rot);
            } else {
                val = arm_read_reg(insn & 0xFu, cur_pc);
            }
            uint32_t mask = 0;
            if (insn & (1u << 16)) mask |= 0x000000FFu; // c
            if (insn & (1u << 17)) mask |= 0x0000FF00u; // x
            if (insn & (1u << 18)) mask |= 0x00FF0000u; // s
            if (insn & (1u << 19)) mask |= 0xFF000000u; // f

            if (insn & (1u << 22)) {
                set_spsr((get_spsr() & ~mask) | (val & mask));
            } else {
                uint32_t cur_mode = cpsr_ & 0x1Fu;
                if (cur_mode == static_cast<uint32_t>(ArmMode::USR)) {
                    mask &= 0xFF000000u;
                }
                uint32_t next = (cpsr_ & ~mask) | (val & mask);
                set_cpsr_with_mode(next);
            }
            return;
        }
    }

    bool reg_shift = ((insn & (1u << 25)) == 0) && ((insn & (1u << 4)) != 0);
    bool carry_out = false;
    uint32_t op2 = eval_shifter_operand(insn, cur_pc, carry_out);
    uint32_t op1 = arm_read_reg(rn_idx, cur_pc, reg_shift);
    uint32_t cin = (cpsr_ & FLAG_C) ? 1u : 0u;

    uint32_t res = 0;
    bool write_rd = true;
    bool logic_op = false;

    switch (opcode) {
        case 0x0: res = op1 & op2; logic_op = true; break;                        // AND
        case 0x1: res = op1 ^ op2; logic_op = true; break;                        // EOR
        case 0x2: res = op1 - op2; if (S && rd_idx != 15) sub_flags(op1, op2, res); break; // SUB
        case 0x3: res = op2 - op1; if (S && rd_idx != 15) sub_flags(op2, op1, res); break; // RSB
        case 0x4: res = op1 + op2; if (S && rd_idx != 15) add_flags(op1, op2, res); break; // ADD
        case 0x5: res = op1 + op2 + cin; if (S && rd_idx != 15) adc_flags(op1, op2, cin, res); break; // ADC
        case 0x6: res = op1 - op2 - (1u - cin); if (S && rd_idx != 15) sbc_flags(op1, op2, cin, res); break; // SBC
        case 0x7: res = op2 - op1 - (1u - cin); if (S && rd_idx != 15) sbc_flags(op2, op1, cin, res); break; // RSC
        case 0x8: res = op1 & op2; write_rd = false; logic_op = true; break;      // TST
        case 0x9: res = op1 ^ op2; write_rd = false; logic_op = true; break;      // TEQ
        case 0xA: res = op1 - op2; write_rd = false; if (S) sub_flags(op1, op2, res); break; // CMP
        case 0xB: res = op1 + op2; write_rd = false; if (S) add_flags(op1, op2, res); break; // CMN
        case 0xC: res = op1 | op2; logic_op = true; break;                        // ORR
        case 0xD: res = op2; logic_op = true; break;                              // MOV
        case 0xE: res = op1 & ~op2; logic_op = true; break;                       // BIC
        case 0xF: res = ~op2; logic_op = true; break;                             // MVN
    }

    if (S && logic_op && rd_idx != 15) {
        set_nz(res);
        if (carry_out) cpsr_ |= FLAG_C;
        else cpsr_ &= ~FLAG_C;
    }

    if (write_rd) {
        if (rd_idx == 15) {
            if (S) {
                set_cpsr_with_mode(get_spsr());
            }
            if (cpsr_ & FLAG_T) {
                r_[15] = res & ~1u;
            } else {
                r_[15] = res & ~3u;
            }
        } else {
            r_[rd_idx] = res;
        }
    }
}

void ArmCpu::exec_multiply(uint32_t insn, uint32_t cur_pc) {
    bool S = (insn & (1u << 20)) != 0;
    uint32_t rm = arm_read_reg(insn & 0xFu, cur_pc);
    uint32_t rs = arm_read_reg((insn >> 8) & 0xFu, cur_pc);
    uint32_t rn_idx = (insn >> 12) & 0xFu;
    uint32_t rd_idx = (insn >> 16) & 0xFu;

    if (insn & (1u << 23)) {
        // Long multiply: UMULL, UMLAL, SMULL, SMLAL
        bool is_signed = (insn & (1u << 22)) != 0;
        bool accum = (insn & (1u << 21)) != 0;
        uint64_t prod = is_signed
                            ? static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(rm)) *
                                                    static_cast<int64_t>(static_cast<int32_t>(rs)))
                            : (static_cast<uint64_t>(rm) * static_cast<uint64_t>(rs));
        if (accum) {
            uint64_t acc = (static_cast<uint64_t>(r_[rd_idx]) << 32) | r_[rn_idx];
            prod += acc;
        }
        r_[rn_idx] = static_cast<uint32_t>(prod & 0xFFFFFFFFu);
        r_[rd_idx] = static_cast<uint32_t>(prod >> 32);
        if (S) {
            cpsr_ &= ~(FLAG_N | FLAG_Z);
            if (prod >> 63) cpsr_ |= FLAG_N;
            if (prod == 0) cpsr_ |= FLAG_Z;
        }
    } else {
        // MUL / MLA
        uint32_t res = rm * rs;
        if (insn & (1u << 21)) {
            res += arm_read_reg(rn_idx, cur_pc);
        }
        r_[rd_idx] = res;
        if (S) {
            set_nz(res);
        }
    }
}

void ArmCpu::exec_dsp_mul_or_q(uint32_t insn, uint32_t cur_pc) {
    if ((insn & 0x0F9000F0u) == 0x01000050u) {
        // QADD, QSUB, QDADD, QDSUB
        uint32_t op = (insn >> 21) & 3u;
        int64_t rm = static_cast<int32_t>(arm_read_reg(insn & 0xFu, cur_pc));
        int64_t rn = static_cast<int32_t>(arm_read_reg((insn >> 16) & 0xFu, cur_pc));
        uint32_t rd = (insn >> 12) & 0xFu;

        auto sat32 = [&](int64_t v) -> uint32_t {
            if (v > 0x7FFFFFFFLL) { cpsr_ |= FLAG_Q; return 0x7FFFFFFFu; }
            if (v < -0x80000000LL) { cpsr_ |= FLAG_Q; return 0x80000000u; }
            return static_cast<uint32_t>(static_cast<int32_t>(v));
        };

        if (op == 2 || op == 3) {
            int64_t doubled = rn * 2;
            if (doubled > 0x7FFFFFFFLL) { cpsr_ |= FLAG_Q; doubled = 0x7FFFFFFFLL; }
            else if (doubled < -0x80000000LL) { cpsr_ |= FLAG_Q; doubled = -0x80000000LL; }
            rn = doubled;
        }
        int64_t res = (op == 0 || op == 2) ? (rm + rn) : (rm - rn);
        r_[rd] = sat32(res);
        return;
    }

    // SMLAxy / SMLAWy / SMULWy / SMLALxy / SMULxy
    uint32_t op = (insn >> 21) & 3u;
    int32_t rm = static_cast<int32_t>(arm_read_reg(insn & 0xFu, cur_pc));
    int32_t rs = static_cast<int32_t>(arm_read_reg((insn >> 8) & 0xFu, cur_pc));
    uint32_t rn_idx = (insn >> 12) & 0xFu;
    uint32_t rd_idx = (insn >> 16) & 0xFu;
    bool x = (insn & (1u << 5)) != 0;
    bool y = (insn & (1u << 6)) != 0;

    int32_t op1 = static_cast<int16_t>(x ? (rm >> 16) : (rm & 0xFFFF));
    int32_t op2 = static_cast<int16_t>(y ? (rs >> 16) : (rs & 0xFFFF));

    switch (op) {
        case 0: { // SMLAxy
            int64_t prod = static_cast<int64_t>(op1) * op2 + static_cast<int32_t>(r_[rn_idx]);
            if (prod > 0x7FFFFFFFLL || prod < -0x80000000LL) cpsr_ |= FLAG_Q;
            r_[rd_idx] = static_cast<uint32_t>(static_cast<int32_t>(prod));
            break;
        }
        case 1: { // SMLAWy / SMULWy
            int64_t prod = (static_cast<int64_t>(rm) * op2) >> 16;
            if (!x) {
                prod += static_cast<int32_t>(r_[rn_idx]);
                if (prod > 0x7FFFFFFFLL || prod < -0x80000000LL) cpsr_ |= FLAG_Q;
            }
            r_[rd_idx] = static_cast<uint32_t>(static_cast<int32_t>(prod));
            break;
        }
        case 2: { // SMLALxy
            int64_t acc = static_cast<int64_t>((static_cast<uint64_t>(r_[rd_idx]) << 32) | r_[rn_idx]);
            acc += static_cast<int64_t>(op1) * op2;
            r_[rn_idx] = static_cast<uint32_t>(static_cast<uint64_t>(acc) & 0xFFFFFFFFu);
            r_[rd_idx] = static_cast<uint32_t>(static_cast<uint64_t>(acc) >> 32);
            break;
        }
        case 3: // SMULxy
            r_[rd_idx] = static_cast<uint32_t>(op1 * op2);
            break;
    }
}

void ArmCpu::exec_single_transfer(uint32_t insn, uint32_t cur_pc) {
    bool I = (insn & (1u << 25)) != 0;
    bool P = (insn & (1u << 24)) != 0;
    bool U = (insn & (1u << 23)) != 0;
    bool B = (insn & (1u << 22)) != 0;
    bool W = (insn & (1u << 21)) != 0;
    bool L = (insn & (1u << 20)) != 0;

    uint32_t rn_idx = (insn >> 16) & 0xFu;
    uint32_t rd_idx = (insn >> 12) & 0xFu;
    uint32_t base = arm_read_reg(rn_idx, cur_pc);

    uint32_t offset = 0;
    if (!I) {
        offset = insn & 0xFFFu;
    } else {
        uint32_t rm = arm_read_reg(insn & 0xFu, cur_pc);
        uint32_t shift_type = (insn >> 5) & 3u;
        uint32_t amount = (insn >> 7) & 0x1Fu;
        switch (shift_type) {
            case 0: offset = rm << amount; break;
            case 1: offset = (amount == 0) ? 0u : (rm >> amount); break;
            case 2: offset = (amount == 0) ? ((rm >> 31) ? 0xFFFFFFFFu : 0u)
                                           : static_cast<uint32_t>(static_cast<int32_t>(rm) >> amount);
                    break;
            case 3:
                if (amount == 0) {
                    offset = ((cpsr_ & FLAG_C) ? (1u << 31) : 0u) | (rm >> 1);
                } else {
                    offset = rotr32(rm, amount);
                }
                break;
        }
    }

    uint32_t addr = P ? (U ? (base + offset) : (base - offset)) : base;

    if (L) {
        uint32_t val = 0;
        if (B) {
            val = mem_.read8(addr, cur_pc);
        } else {
            uint32_t raw = mem_.read32(addr, cur_pc);
            val = rotr32(raw, (addr & 3u) * 8u);
        }
        if (!P || W) {
            r_[rn_idx] = U ? (base + offset) : (base - offset);
        }
        if (rd_idx == 15) {
            if (val & 1u) {
                cpsr_ |= FLAG_T;
                r_[15] = val & ~1u;
            } else {
                cpsr_ &= ~FLAG_T;
                r_[15] = val & ~3u;
            }
        } else {
            r_[rd_idx] = val;
        }
    } else {
        uint32_t val = arm_read_reg(rd_idx, cur_pc, true);
        if (B) {
            mem_.write8(addr, static_cast<uint8_t>(val & 0xFFu), cur_pc);
        } else {
            mem_.write32(addr, val, cur_pc);
        }
        if (!P || W) {
            r_[rn_idx] = U ? (base + offset) : (base - offset);
        }
    }
}

void ArmCpu::exec_halfword_transfer(uint32_t insn, uint32_t cur_pc) {
    bool P = (insn & (1u << 24)) != 0;
    bool U = (insn & (1u << 23)) != 0;
    bool I = (insn & (1u << 22)) != 0;
    bool W = (insn & (1u << 21)) != 0;
    bool L = (insn & (1u << 20)) != 0;
    uint32_t sh = (insn >> 5) & 3u;

    uint32_t rn_idx = (insn >> 16) & 0xFu;
    uint32_t rd_idx = (insn >> 12) & 0xFu;
    uint32_t base = arm_read_reg(rn_idx, cur_pc);

    uint32_t offset = I ? (((insn >> 4) & 0xF0u) | (insn & 0xFu)) : arm_read_reg(insn & 0xFu, cur_pc);
    uint32_t addr = P ? (U ? (base + offset) : (base - offset)) : base;

    if (!L && (sh == 2 || sh == 3)) {
        // LDRD (sh==2) / STRD (sh==3)
        if (sh == 2) {
            uint32_t v0 = mem_.read32(addr, cur_pc);
            uint32_t v1 = mem_.read32(addr + 4u, cur_pc);
            if (!P || W) r_[rn_idx] = U ? (base + offset) : (base - offset);
            r_[rd_idx] = v0;
            r_[(rd_idx + 1) & 15u] = v1;
        } else {
            mem_.write32(addr, arm_read_reg(rd_idx, cur_pc), cur_pc);
            mem_.write32(addr + 4u, arm_read_reg((rd_idx + 1) & 15u, cur_pc), cur_pc);
            if (!P || W) r_[rn_idx] = U ? (base + offset) : (base - offset);
        }
        return;
    }

    if (L) {
        uint32_t val = 0;
        if (sh == 1) {
            val = mem_.read16(addr, cur_pc);
        } else if (sh == 2) {
            val = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(mem_.read8(addr, cur_pc))));
        } else if (sh == 3) {
            val = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(mem_.read16(addr, cur_pc))));
        }
        if (!P || W) {
            r_[rn_idx] = U ? (base + offset) : (base - offset);
        }
        r_[rd_idx] = val;
    } else {
        uint32_t val = arm_read_reg(rd_idx, cur_pc, true);
        mem_.write16(addr, static_cast<uint16_t>(val & 0xFFFFu), cur_pc);
        if (!P || W) {
            r_[rn_idx] = U ? (base + offset) : (base - offset);
        }
    }
}

void ArmCpu::exec_block_transfer(uint32_t insn, uint32_t cur_pc) {
    bool P = (insn & (1u << 24)) != 0;
    bool U = (insn & (1u << 23)) != 0;
    bool S = (insn & (1u << 22)) != 0;
    bool W = (insn & (1u << 21)) != 0;
    bool L = (insn & (1u << 20)) != 0;
    uint32_t rn_idx = (insn >> 16) & 0xFu;
    uint32_t reg_list = insn & 0xFFFFu;

    uint32_t count = static_cast<uint32_t>(std::popcount(reg_list));
    uint32_t base = r_[rn_idx];
    uint32_t start_addr = 0;
    uint32_t new_base = U ? (base + count * 4u) : (base - count * 4u);

    if (U) {
        start_addr = P ? (base + 4u) : base;
    } else {
        start_addr = P ? (base - count * 4u) : (base - count * 4u + 4u);
    }

    bool user_bank = S && (!L || ((reg_list & (1u << 15)) == 0));
    uint32_t addr = start_addr;

    if (L) {
        for (uint32_t i = 0; i < 16u; ++i) {
            if ((reg_list & (1u << i)) == 0) continue;
            uint32_t v = mem_.read32(addr, cur_pc);
            addr += 4u;
            if (i == 15u) {
                if (S) {
                    set_cpsr_with_mode(get_spsr());
                }
                if (v & 1u) {
                    cpsr_ |= FLAG_T;
                    r_[15] = v & ~1u;
                } else {
                    cpsr_ &= ~FLAG_T;
                    r_[15] = v & ~3u;
                }
            } else if (user_bank && i >= 8u) {
                if (i < 13u) usr_r8_14_[i - 8u] = v;
                else usr_r8_14_[i - 8u] = v;
            } else {
                r_[i] = v;
            }
        }
        // Only write back if Rn is NOT in reg_list
        if (W && ((reg_list & (1u << rn_idx)) == 0)) {
            r_[rn_idx] = new_base;
        }
    } else {
        for (uint32_t i = 0; i < 16u; ++i) {
            if ((reg_list & (1u << i)) == 0) continue;
            uint32_t v = 0;
            if (i == 15u) {
                v = cur_pc + 12u;
            } else if (user_bank && i >= 8u) {
                v = usr_r8_14_[i - 8u];
            } else {
                v = r_[i];
            }
            mem_.write32(addr, v, cur_pc);
            addr += 4u;
        }
        if (W) {
            r_[rn_idx] = new_base;
        }
    }
}

void ArmCpu::exec_coproc(uint32_t insn, uint32_t cur_pc) {
    uint32_t cp_num = (insn >> 8) & 0xFu;
    if (cp_num != 15u) {
        if (non_cp15_warns_ < 10) {
            std::printf("[CP WARN] Non-CP15 insn 0x%08x (cp%u) at pc=0x%08x\n",
                        insn, cp_num, cur_pc);
            non_cp15_warns_++;
        }
        return;
    }

    if ((insn & (1u << 4)) == 0) {
        // CDP p15 -> no-op
        return;
    }

    bool L = (insn & (1u << 20)) != 0; // 1=MRC, 0=MCR
    uint32_t opc1 = (insn >> 21) & 7u;
    uint32_t crn = (insn >> 16) & 0xFu;
    uint32_t rd = (insn >> 12) & 0xFu;
    uint32_t crm = insn & 0xFu;
    uint32_t opc2 = (insn >> 5) & 7u;

    if (L) {
        // MRC
        uint32_t val = 0;
        switch (crn) {
            case 0:
                if (opc2 == 0) val = 0x41069265u;      // ARM926EJ-S Main ID
                else if (opc2 == 1) val = 0x1D112152u; // Cache Type
                else val = 0x00000001u;                // TCM status
                break;
            case 1: val = cp15_ctrl_; break;
            case 2: val = cp15_ttbr_; break;
            case 3: val = cp15_dacr_; break;
            case 5: val = cp15_fsr_; break;
            case 6: val = cp15_far_; break;
            case 7:
                if (crm == 10 && opc2 == 3) {
                    // Test and clean D-cache -> Z=1 (clean)
                    cpsr_ |= FLAG_Z;
                    return;
                }
                if (crm == 14 && opc2 == 3) {
                    cpsr_ |= FLAG_Z;
                    return;
                }
                val = 0;
                break;
            case 13: val = (opc2 == 0) ? cp15_fcse_ : cp15_ctx_; break;
            default: val = 0; break;
        }
        if (rd == 15u) {
            cpsr_ = (cpsr_ & 0x0FFFFFFFu) | (val & 0xF0000000u);
        } else {
            r_[rd] = val;
        }
    } else {
        // MCR
        uint32_t val = arm_read_reg(rd, cur_pc);
        switch (crn) {
            case 1:
                cp15_ctrl_ = val;
                mem_.set_mmu_enabled((val & 1u) != 0);
                break;
            case 2:
                cp15_ttbr_ = val & 0xFFFFC000u;
                mem_.set_ttbr(cp15_ttbr_);
                break;
            case 3:
                cp15_dacr_ = val;
                break;
            case 5: cp15_fsr_ = val; break;
            case 6: cp15_far_ = val; break;
            case 7:
                // Cache / WFI ops -> no-op
                break;
            case 8:
                // CP15 TLB invalidate
                mem_.flush_tlb();
                break;
            case 13:
                if (opc2 == 0) cp15_fcse_ = val;
                else cp15_ctx_ = val;
                break;
            default:
                (void)opc1;
                break;
        }
    }
}

void ArmCpu::exec_thumb(uint16_t insn, uint32_t cur_pc) {
    uint32_t top3 = (insn >> 13) & 7u;
    switch (top3) {
        case 0: {
            uint32_t op = (insn >> 11) & 3u;
            uint32_t rd = insn & 7u;
            uint32_t rs = (insn >> 3) & 7u;
            if (op == 3u) {
                // Add/sub
                bool imm = (insn & (1u << 10)) != 0;
                bool sub = (insn & (1u << 9)) != 0;
                uint32_t rn_imm = (insn >> 6) & 7u;
                uint32_t op2 = imm ? rn_imm : r_[rn_imm];
                uint32_t op1 = r_[rs];
                uint32_t res = sub ? (op1 - op2) : (op1 + op2);
                if (sub) sub_flags(op1, op2, res);
                else add_flags(op1, op2, res);
                r_[rd] = res;
            } else {
                // Move shifted register
                uint32_t imm5 = (insn >> 6) & 0x1Fu;
                uint32_t val = r_[rs];
                uint32_t res = val;
                if (op == 0) {
                    if (imm5 != 0) {
                        if ((val >> (32u - imm5)) & 1u) cpsr_ |= FLAG_C;
                        else cpsr_ &= ~FLAG_C;
                        res = val << imm5;
                    }
                } else if (op == 1) {
                    if (imm5 == 0) {
                        if (val >> 31) cpsr_ |= FLAG_C;
                        else cpsr_ &= ~FLAG_C;
                        res = 0;
                    } else {
                        if ((val >> (imm5 - 1u)) & 1u) cpsr_ |= FLAG_C;
                        else cpsr_ &= ~FLAG_C;
                        res = val >> imm5;
                    }
                } else {
                    if (imm5 == 0) {
                        if (val >> 31) { cpsr_ |= FLAG_C; res = 0xFFFFFFFFu; }
                        else { cpsr_ &= ~FLAG_C; res = 0; }
                    } else {
                        if ((val >> (imm5 - 1u)) & 1u) cpsr_ |= FLAG_C;
                        else cpsr_ &= ~FLAG_C;
                        res = static_cast<uint32_t>(static_cast<int32_t>(val) >> imm5);
                    }
                }
                set_nz(res);
                r_[rd] = res;
            }
            return;
        }
        case 1: {
            // MOV/CMP/ADD/SUB imm8
            uint32_t op = (insn >> 11) & 3u;
            uint32_t rd = (insn >> 8) & 7u;
            uint32_t imm8 = insn & 0xFFu;
            uint32_t res = 0;
            switch (op) {
                case 0: res = imm8; set_nz(res); r_[rd] = res; break;
                case 1: res = r_[rd] - imm8; sub_flags(r_[rd], imm8, res); break;
                case 2: res = r_[rd] + imm8; add_flags(r_[rd], imm8, res); r_[rd] = res; break;
                case 3: res = r_[rd] - imm8; sub_flags(r_[rd], imm8, res); r_[rd] = res; break;
            }
            return;
        }
        case 2: {
            if ((insn & 0xFC00u) == 0x4000u) {
                // ALU operations
                uint32_t op = (insn >> 6) & 0xFu;
                uint32_t rd = insn & 7u;
                uint32_t rs = (insn >> 3) & 7u;
                uint32_t a = r_[rd];
                uint32_t b = r_[rs];
                uint32_t res = 0;
                switch (op) {
                    case 0x0: res = a & b; set_nz(res); r_[rd] = res; break;
                    case 0x1: res = a ^ b; set_nz(res); r_[rd] = res; break;
                    case 0x2: { // LSL
                        uint32_t s = b & 0xFFu;
                        if (s == 0) res = a;
                        else if (s < 32u) { if ((a >> (32u - s)) & 1u) cpsr_ |= FLAG_C; else cpsr_ &= ~FLAG_C; res = a << s; }
                        else if (s == 32u) { if (a & 1u) cpsr_ |= FLAG_C; else cpsr_ &= ~FLAG_C; res = 0; }
                        else { cpsr_ &= ~FLAG_C; res = 0; }
                        set_nz(res); r_[rd] = res;
                        break;
                    }
                    case 0x3: { // LSR
                        uint32_t s = b & 0xFFu;
                        if (s == 0) res = a;
                        else if (s < 32u) { if ((a >> (s - 1u)) & 1u) cpsr_ |= FLAG_C; else cpsr_ &= ~FLAG_C; res = a >> s; }
                        else if (s == 32u) { if (a >> 31) cpsr_ |= FLAG_C; else cpsr_ &= ~FLAG_C; res = 0; }
                        else { cpsr_ &= ~FLAG_C; res = 0; }
                        set_nz(res); r_[rd] = res;
                        break;
                    }
                    case 0x4: { // ASR
                        uint32_t s = b & 0xFFu;
                        if (s == 0) res = a;
                        else if (s < 32u) { if ((a >> (s - 1u)) & 1u) cpsr_ |= FLAG_C; else cpsr_ &= ~FLAG_C; res = static_cast<uint32_t>(static_cast<int32_t>(a) >> s); }
                        else { if (a >> 31) { cpsr_ |= FLAG_C; res = 0xFFFFFFFFu; } else { cpsr_ &= ~FLAG_C; res = 0; } }
                        set_nz(res); r_[rd] = res;
                        break;
                    }
                    case 0x5: { uint32_t c = (cpsr_ & FLAG_C) ? 1u : 0u; res = a + b + c; adc_flags(a, b, c, res); r_[rd] = res; break; }
                    case 0x6: { uint32_t c = (cpsr_ & FLAG_C) ? 1u : 0u; res = a - b - (1u - c); sbc_flags(a, b, c, res); r_[rd] = res; break; }
                    case 0x7: { // ROR
                        uint32_t s = b & 0xFFu;
                        if (s == 0) res = a;
                        else {
                            uint32_t eff = s & 31u;
                            res = eff ? rotr32(a, eff) : a;
                            if (res >> 31) cpsr_ |= FLAG_C; else cpsr_ &= ~FLAG_C;
                        }
                        set_nz(res); r_[rd] = res;
                        break;
                    }
                    case 0x8: set_nz(a & b); break;
                    case 0x9: res = 0u - b; sub_flags(0, b, res); r_[rd] = res; break;
                    case 0xA: res = a - b; sub_flags(a, b, res); break;
                    case 0xB: res = a + b; add_flags(a, b, res); break;
                    case 0xC: res = a | b; set_nz(res); r_[rd] = res; break;
                    case 0xD: res = a * b; set_nz(res); r_[rd] = res; break;
                    case 0xE: res = a & ~b; set_nz(res); r_[rd] = res; break;
                    case 0xF: res = ~b; set_nz(res); r_[rd] = res; break;
                }
                return;
            }
            if ((insn & 0xFC00u) == 0x4400u) {
                // Hi register ops / BX / BLX
                uint32_t op = (insn >> 8) & 3u;
                uint32_t rd = (insn & 7u) | ((insn & (1u << 7)) ? 8u : 0u);
                uint32_t rs = ((insn >> 3) & 7u) | ((insn & (1u << 6)) ? 8u : 0u);
                auto read_t = [&](uint32_t idx) -> uint32_t {
                    return (idx == 15u) ? (cur_pc + 4u) : r_[idx];
                };
                if (op == 3u) {
                    uint32_t target = read_t(rs);
                    if (insn & (1u << 7)) {
                        r_[14] = (cur_pc + 2u) | 1u;
                    }
                    if (target & 1u) {
                        cpsr_ |= FLAG_T;
                        r_[15] = target & ~1u;
                    } else {
                        cpsr_ &= ~FLAG_T;
                        r_[15] = target & ~3u;
                    }
                } else {
                    uint32_t b = read_t(rs);
                    if (op == 0) {
                        uint32_t res = read_t(rd) + b;
                        if (rd == 15u) r_[15] = res & ~1u;
                        else r_[rd] = res;
                    } else if (op == 1) {
                        uint32_t a = read_t(rd);
                        sub_flags(a, b, a - b);
                    } else {
                        if (rd == 15u) r_[15] = b & ~1u;
                        else r_[rd] = b;
                    }
                }
                return;
            }
            if ((insn & 0xF800u) == 0x4800u) {
                // LDR Rd, [PC, #imm]
                uint32_t rd = (insn >> 8) & 7u;
                uint32_t addr = ((cur_pc + 4u) & ~3u) + ((insn & 0xFFu) << 2);
                r_[rd] = mem_.read32(addr, cur_pc);
                return;
            }
            // Reg-offset load/store (0x5000..0x5FFF)
            uint32_t addr = r_[(insn >> 3) & 7u] + r_[(insn >> 6) & 7u];
            uint32_t rd = insn & 7u;
            uint32_t op = (insn >> 9) & 7u;
            switch (op) {
                case 0: mem_.write32(addr, r_[rd], cur_pc); break;
                case 1: mem_.write16(addr, static_cast<uint16_t>(r_[rd]), cur_pc); break;
                case 2: mem_.write8(addr, static_cast<uint8_t>(r_[rd]), cur_pc); break;
                case 3: r_[rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(mem_.read8(addr, cur_pc)))); break;
                case 4: r_[rd] = rotr32(mem_.read32(addr, cur_pc), (addr & 3u) * 8u); break;
                case 5: r_[rd] = mem_.read16(addr, cur_pc); break;
                case 6: r_[rd] = mem_.read8(addr, cur_pc); break;
                case 7: r_[rd] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(mem_.read16(addr, cur_pc)))); break;
            }
            return;
        }
        case 3: {
            // Imm-offset LDR/STR/LDRB/STRB
            uint32_t op = (insn >> 11) & 3u;
            uint32_t off5 = (insn >> 6) & 0x1Fu;
            uint32_t rn = (insn >> 3) & 7u;
            uint32_t rd = insn & 7u;
            if (op == 0 || op == 1) {
                uint32_t addr = r_[rn] + (off5 << 2);
                if (op == 0) mem_.write32(addr, r_[rd], cur_pc);
                else r_[rd] = rotr32(mem_.read32(addr, cur_pc), (addr & 3u) * 8u);
            } else {
                uint32_t addr = r_[rn] + off5;
                if (op == 2) mem_.write8(addr, static_cast<uint8_t>(r_[rd]), cur_pc);
                else r_[rd] = mem_.read8(addr, cur_pc);
            }
            return;
        }
        case 4: {
            uint32_t rd = insn & 7u;
            if ((insn & 0xF000u) == 0x8000u) {
                uint32_t addr = r_[(insn >> 3) & 7u] + (((insn >> 6) & 0x1Fu) << 1);
                if (insn & (1u << 11)) r_[rd] = mem_.read16(addr, cur_pc);
                else mem_.write16(addr, static_cast<uint16_t>(r_[rd]), cur_pc);
            } else {
                uint32_t r_sp = (insn >> 8) & 7u;
                uint32_t addr = r_[13] + ((insn & 0xFFu) << 2);
                if (insn & (1u << 11)) r_[r_sp] = rotr32(mem_.read32(addr, cur_pc), (addr & 3u) * 8u);
                else mem_.write32(addr, r_[r_sp], cur_pc);
            }
            return;
        }
        case 5: {
            if ((insn & 0xF000u) == 0xA000u) {
                // ADD Rd, PC/SP, #imm8*4
                uint32_t rd = (insn >> 8) & 7u;
                uint32_t base = (insn & (1u << 11)) ? r_[13] : ((cur_pc + 4u) & ~3u);
                r_[rd] = base + ((insn & 0xFFu) << 2);
            } else if ((insn & 0xFF00u) == 0xB000u) {
                // ADD/SUB SP, #imm7*4
                uint32_t off = (insn & 0x7Fu) << 2;
                if (insn & (1u << 7)) r_[13] -= off;
                else r_[13] += off;
            } else if ((insn & 0xF600u) == 0xB400u) {
                // PUSH / POP
                bool is_pop = (insn & (1u << 11)) != 0;
                bool r_bit = (insn & (1u << 8)) != 0;
                uint32_t rlist = insn & 0xFFu;
                if (is_pop) {
                    for (uint32_t i = 0; i < 8u; ++i) {
                        if (rlist & (1u << i)) {
                            r_[i] = mem_.read32(r_[13], cur_pc);
                            r_[13] += 4u;
                        }
                    }
                    if (r_bit) {
                        uint32_t v = mem_.read32(r_[13], cur_pc);
                        r_[13] += 4u;
                        if (v & 1u) { cpsr_ |= FLAG_T; r_[15] = v & ~1u; }
                        else { cpsr_ &= ~FLAG_T; r_[15] = v & ~3u; }
                    }
                } else {
                    uint32_t cnt = static_cast<uint32_t>(std::popcount(rlist)) + (r_bit ? 1u : 0u);
                    r_[13] -= cnt * 4u;
                    uint32_t addr = r_[13];
                    for (uint32_t i = 0; i < 8u; ++i) {
                        if (rlist & (1u << i)) {
                            mem_.write32(addr, r_[i], cur_pc);
                            addr += 4u;
                        }
                    }
                    if (r_bit) mem_.write32(addr, r_[14], cur_pc);
                }
            } else if ((insn & 0xFF00u) == 0xBE00u) {
                halted_ = true;
                halt_reason_ = "Thumb BKPT";
            }
            return;
        }
        case 6: {
            if ((insn & 0xF000u) == 0xC000u) {
                // LDMIA / STMIA
                bool is_load = (insn & (1u << 11)) != 0;
                uint32_t rn = (insn >> 8) & 7u;
                uint32_t rlist = insn & 0xFFu;
                uint32_t addr = r_[rn];
                for (uint32_t i = 0; i < 8u; ++i) {
                    if ((rlist & (1u << i)) == 0) continue;
                    if (is_load) r_[i] = mem_.read32(addr, cur_pc);
                    else mem_.write32(addr, r_[i], cur_pc);
                    addr += 4u;
                }
                if (!is_load || ((rlist & (1u << rn)) == 0)) {
                    r_[rn] = addr;
                }
            } else if ((insn & 0xFF00u) == 0xDF00u) {
                raise_swi();
            } else {
                uint32_t cond = (insn >> 8) & 0xFu;
                if (cond_passed(cond)) {
                    int32_t off = sign_extend(insn & 0xFFu, 8) << 1;
                    r_[15] = static_cast<uint32_t>(static_cast<int32_t>(cur_pc + 4u) + off);
                }
            }
            return;
        }
        case 7: {
            uint32_t h = (insn >> 11) & 3u;
            if (h == 0) {
                int32_t off = sign_extend(insn & 0x7FFu, 11) << 1;
                r_[15] = static_cast<uint32_t>(static_cast<int32_t>(cur_pc + 4u) + off);
            } else if (h == 2) {
                int32_t off = sign_extend(insn & 0x7FFu, 11) << 12;
                r_[14] = static_cast<uint32_t>(static_cast<int32_t>(cur_pc + 4u) + off);
            } else if (h == 3 || h == 1) {
                uint32_t target = r_[14] + ((insn & 0x7FFu) << 1);
                r_[14] = (cur_pc + 2u) | 1u;
                if (h == 1) {
                    cpsr_ &= ~FLAG_T;
                    r_[15] = target & ~3u;
                } else {
                    r_[15] = target & ~1u;
                }
            }
            return;
        }
    }
}

void ArmCpu::dump_regs() const {
    std::printf("  R0=%08x R1=%08x R2=%08x R3=%08x  R4=%08x R5=%08x R6=%08x R7=%08x\n",
                r_[0], r_[1], r_[2], r_[3], r_[4], r_[5], r_[6], r_[7]);
    std::printf("  R8=%08x R9=%08x R10=%08x R11=%08x R12=%08x SP=%08x LR=%08x PC=%08x\n",
                r_[8], r_[9], r_[10], r_[11], r_[12], r_[13], r_[14], r_[15]);
    std::printf("  CPSR=%08x (mode=0x%02x, %c%c%c%c%s%s)  MMU=%s TTBR=%08x\n",
                cpsr_, cpsr_ & 0x1Fu,
                (cpsr_ & FLAG_N) ? 'N' : '-',
                (cpsr_ & FLAG_Z) ? 'Z' : '-',
                (cpsr_ & FLAG_C) ? 'C' : '-',
                (cpsr_ & FLAG_V) ? 'V' : '-',
                (cpsr_ & FLAG_I) ? " IRQ_OFF" : " IRQ_ON",
                (cpsr_ & FLAG_T) ? " THUMB" : "",
                mem_.mmu_enabled() ? "ON" : "OFF",
                cp15_ttbr_);
}

void ArmCpu::dump_recent_pcs(FILE* out) const {
    if (!out) return;
    std::fprintf(out, "  Last 32 PCs (oldest -> newest):\n");
    uint32_t count = (recent_pc_pos_ < 32u) ? recent_pc_pos_ : 32u;
    uint32_t start = (recent_pc_pos_ >= 32u) ? (recent_pc_pos_ - 32u) : 0u;
    for (uint32_t i = 0; i < count; ++i) {
        if ((i & 7u) == 0u) std::fprintf(out, "   ");
        std::fprintf(out, " 0x%08x", recent_pcs_[(start + i) & 31u]);
        if (((i & 7u) == 7u) || (i + 1u == count)) std::fprintf(out, "\n");
    }
}
