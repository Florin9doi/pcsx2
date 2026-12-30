// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "ARM7.h"
#include "MechaBoard.h"

#include <bit>
#include <cstring>

using namespace Mecha;

ARM7::ARM7(ARMBus& bus)
	: m_bus(bus)
{
	Reset();
}

void ARM7::Reset()
{
	std::memset(m_r, 0, sizeof(m_r));
	std::memset(m_spsr, 0, sizeof(m_spsr));
	std::memset(m_bank_r13, 0, sizeof(m_bank_r13));
	std::memset(m_bank_r14, 0, sizeof(m_bank_r14));
	std::memset(m_fiq_r8_12, 0, sizeof(m_fiq_r8_12));
	std::memset(m_usr_r8_12, 0, sizeof(m_usr_r8_12));
	m_cpsr = MODE_SVC | FLAG_I | FLAG_F;
	m_r[15] = 0;
	m_idle = false;
	m_cycles = 0;
	m_total_cycles = 0;
}

int ARM7::BankOf(u32 mode)
{
	switch (mode & 0x1F)
	{
		case MODE_FIQ: return BANK_FIQ;
		case MODE_IRQ: return BANK_IRQ;
		case MODE_SVC: return BANK_SVC;
		case MODE_ABT: return BANK_ABT;
		case MODE_UND: return BANK_UND;
		default: return BANK_USR;
	}
}

void ARM7::SwitchMode(u32 new_mode)
{
	const u32 old_mode = m_cpsr & 0x1F;
	const int old_bank = BankOf(old_mode);
	const int new_bank = BankOf(new_mode);
	if (old_bank != new_bank)
	{
		m_bank_r13[old_bank] = m_r[13];
		m_bank_r14[old_bank] = m_r[14];
		if (old_bank == BANK_FIQ)
		{
			for (int i = 0; i < 5; i++)
			{
				m_fiq_r8_12[i] = m_r[8 + i];
				m_r[8 + i] = m_usr_r8_12[i];
			}
		}
		else if (new_bank == BANK_FIQ)
		{
			for (int i = 0; i < 5; i++)
			{
				m_usr_r8_12[i] = m_r[8 + i];
				m_r[8 + i] = m_fiq_r8_12[i];
			}
		}
		m_r[13] = m_bank_r13[new_bank];
		m_r[14] = m_bank_r14[new_bank];
	}
	m_cpsr = (m_cpsr & ~0x1Fu) | (new_mode & 0x1F);
}

void ARM7::SetCPSR(u32 value)
{
	if ((value & 0x1F) != (m_cpsr & 0x1F))
		SwitchMode(value & 0x1F);
	m_cpsr = value;
}

bool ARM7::HasSPSR() const
{
	return BankOf(m_cpsr) != BANK_USR;
}

u32& ARM7::SPSR()
{
	return m_spsr[BankOf(m_cpsr)];
}

void ARM7::Exception(u32 vector, u32 mode, u32 return_addr, bool disable_fiq)
{
	const u32 old_cpsr = m_cpsr;
	SwitchMode(mode);
	m_spsr[BankOf(mode)] = old_cpsr;
	m_r[14] = return_addr;
	m_cpsr &= ~FLAG_T;
	m_cpsr |= FLAG_I;
	if (disable_fiq)
		m_cpsr |= FLAG_F;
	m_r[15] = vector;
}

void ARM7::BranchExchange(u32 addr)
{
	if (addr & 1)
	{
		m_cpsr |= FLAG_T;
		m_r[15] = addr & ~1u;
	}
	else
	{
		m_cpsr &= ~FLAG_T;
		m_r[15] = addr & ~3u;
	}
}

bool ARM7::CheckCondition(u32 cond) const
{
	const bool n = (m_cpsr & FLAG_N) != 0;
	const bool z = (m_cpsr & FLAG_Z) != 0;
	const bool c = (m_cpsr & FLAG_C) != 0;
	const bool v = (m_cpsr & FLAG_V) != 0;
	switch (cond)
	{
		case 0x0: return z;
		case 0x1: return !z;
		case 0x2: return c;
		case 0x3: return !c;
		case 0x4: return n;
		case 0x5: return !n;
		case 0x6: return v;
		case 0x7: return !v;
		case 0x8: return c && !z;
		case 0x9: return !c || z;
		case 0xA: return n == v;
		case 0xB: return n != v;
		case 0xC: return !z && (n == v);
		case 0xD: return z || (n != v);
		case 0xE: return true;
		default: return false;
	}
}

void ARM7::SetNZ(u32 result)
{
	m_cpsr &= ~(FLAG_N | FLAG_Z);
	if (result & 0x80000000u)
		m_cpsr |= FLAG_N;
	if (result == 0)
		m_cpsr |= FLAG_Z;
}

u32 ARM7::AluAdd(u32 a, u32 b, u32 carry_in, bool set_flags)
{
	const u64 wide = static_cast<u64>(a) + b + carry_in;
	const u32 result = static_cast<u32>(wide);
	if (set_flags)
	{
		SetNZ(result);
		m_cpsr &= ~(FLAG_C | FLAG_V);
		if (wide >> 32)
			m_cpsr |= FLAG_C;
		if ((~(a ^ b) & (a ^ result)) & 0x80000000u)
			m_cpsr |= FLAG_V;
	}
	return result;
}

u32 ARM7::AluSub(u32 a, u32 b, u32 carry_in, bool set_flags)
{
	// a - b - !carry_in, carry = no borrow.
	const u64 wide = static_cast<u64>(a) + static_cast<u32>(~b) + carry_in;
	const u32 result = static_cast<u32>(wide);
	if (set_flags)
	{
		SetNZ(result);
		m_cpsr &= ~(FLAG_C | FLAG_V);
		if (wide >> 32)
			m_cpsr |= FLAG_C;
		if (((a ^ b) & (a ^ result)) & 0x80000000u)
			m_cpsr |= FLAG_V;
	}
	return result;
}

u32 ARM7::ShiftImm(u32 value, u32 type, u32 amount, bool& carry) const
{
	switch (type)
	{
		case 0: // LSL
			if (amount == 0)
				return value;
			carry = (value >> (32 - amount)) & 1;
			return value << amount;
		case 1: // LSR, #0 means #32
			if (amount == 0)
			{
				carry = value >> 31;
				return 0;
			}
			carry = (value >> (amount - 1)) & 1;
			return value >> amount;
		case 2: // ASR, #0 means #32
			if (amount == 0)
			{
				carry = value >> 31;
				return (value & 0x80000000u) ? 0xFFFFFFFFu : 0;
			}
			carry = (value >> (amount - 1)) & 1;
			return static_cast<u32>(static_cast<s32>(value) >> amount);
		default: // ROR, #0 means RRX
			if (amount == 0)
			{
				const bool old_c = carry;
				carry = value & 1;
				return (value >> 1) | (old_c ? 0x80000000u : 0);
			}
			carry = (value >> (amount - 1)) & 1;
			return std::rotr(value, static_cast<int>(amount));
	}
}

u32 ARM7::ShiftReg(u32 value, u32 type, u32 amount, bool& carry) const
{
	amount &= 0xFF;
	if (amount == 0)
		return value;
	switch (type)
	{
		case 0: // LSL
			if (amount < 32)
			{
				carry = (value >> (32 - amount)) & 1;
				return value << amount;
			}
			carry = (amount == 32) ? (value & 1) : false;
			return 0;
		case 1: // LSR
			if (amount < 32)
			{
				carry = (value >> (amount - 1)) & 1;
				return value >> amount;
			}
			carry = (amount == 32) ? (value >> 31) : false;
			return 0;
		case 2: // ASR
			if (amount < 32)
			{
				carry = (value >> (amount - 1)) & 1;
				return static_cast<u32>(static_cast<s32>(value) >> amount);
			}
			carry = value >> 31;
			return (value & 0x80000000u) ? 0xFFFFFFFFu : 0;
		default: // ROR
			amount &= 31;
			if (amount == 0)
			{
				carry = value >> 31;
				return value;
			}
			carry = (value >> (amount - 1)) & 1;
			return std::rotr(value, static_cast<int>(amount));
	}
}

u32 ARM7::ReadRotated32(u32 addr)
{
	const u32 value = m_bus.Read32(addr & ~3u);
	return std::rotr(value, static_cast<int>((addr & 3) * 8));
}

u32 ARM7::ReadRotated16(u32 addr)
{
	const u32 value = m_bus.Read16(addr & ~1u);
	return (addr & 1) ? std::rotr(value, 8) : value;
}

u32 ARM7::ReadSigned16(u32 addr)
{
	if (addr & 1)
		return static_cast<u32>(static_cast<s32>(static_cast<s8>(m_bus.Read8(addr))));
	return static_cast<u32>(static_cast<s32>(static_cast<s16>(m_bus.Read16(addr))));
}

s32 ARM7::Run(s32 cycles)
{
	m_cycles = 0;
	while (m_cycles < cycles)
	{
		Step();
		if (m_idle)
		{
			// Nothing to do until an interrupt comes: the caller advances time.
			break;
		}
	}
	m_total_cycles += m_cycles;
	return m_cycles;
}

void ARM7::Step()
{
	if (m_fiq_line && !(m_cpsr & FLAG_F))
	{
		m_idle = false;
		Exception(0x1C, MODE_FIQ, m_r[15] + 4, true);
	}
	else if (m_irq_line && !(m_cpsr & FLAG_I))
	{
		m_idle = false;
		Exception(0x18, MODE_IRQ, m_r[15] + 4, false);
	}
	else if (m_idle)
	{
		m_cycles++;
		return;
	}

	m_cur_pc = m_r[15];
	m_history[m_history_pos] = m_cur_pc | ((m_cpsr & FLAG_T) ? 1 : 0);
	m_history_pos = (m_history_pos + 1) % HISTORY;
	if (m_cpsr & FLAG_T)
	{
		const u16 op = m_bus.Read16(m_cur_pc & ~1u);
		m_r[15] = m_cur_pc + 2;
		ExecuteThumb(op);
	}
	else
	{
		const u32 op = m_bus.Read32(m_cur_pc & ~3u);
		m_r[15] = m_cur_pc + 4;
		if (CheckCondition(op >> 28))
			ExecuteARM(op);
	}
	m_cycles++;
}

// ---------------------------------------------------------------------------------------------------------------------
// ARM
// ---------------------------------------------------------------------------------------------------------------------

void ARM7::ExecuteARM(u32 op)
{
	// During execution m_r[15] is the address of the next instruction, the visible PC is the current one + 8.
	m_r[15] = m_cur_pc + 8;
	const u32 next = m_cur_pc + 4;

	// Whether the instruction writes the PC (else the PC moves on to the next instruction).
	bool writes_pc = false;
	if ((op & 0x0C000000) == 0) // data processing, multiply, swap, halfword transfer, MSR/MRS
	{
		const u32 opcode = (op >> 21) & 0xF;
		const bool is_test = (opcode >= 0x8 && opcode <= 0xB);
		if ((op & 0x0E000090) == 0x00000090 && (op & 0x60) != 0)
			writes_pc = (op & 0x00100000) && ((op >> 12) & 0xF) == 15;
		else if (!((op & 0x0E000090) == 0x00000090) && !is_test)
			writes_pc = ((op >> 12) & 0xF) == 15;
	}
	else if ((op & 0x0C000000) == 0x04000000)
		writes_pc = (op & 0x00100000) && ((op >> 12) & 0xF) == 15;
	else if ((op & 0x0E000000) == 0x08000000)
		writes_pc = (op & 0x00100000) && (op & 0x8000);

	auto finish = [&]() {
		if (!writes_pc)
			m_r[15] = next;
	};

	if ((op & 0x0FFFFFF0) == 0x012FFF10) // BX
	{
		BranchExchange(m_r[op & 0xF]);
		return;
	}
	if ((op & 0x0FC000F0) == 0x00000090)
	{
		ArmMultiply(op);
		finish();
		return;
	}
	if ((op & 0x0F8000F0) == 0x00800090)
	{
		ArmMultiplyLong(op);
		finish();
		return;
	}
	if ((op & 0x0FB00FF0) == 0x01000090)
	{
		ArmSwap(op);
		finish();
		return;
	}
	if ((op & 0x0E000090) == 0x00000090 && (op & 0x60) != 0)
	{
		ArmHalfwordTransfer(op);
		finish();
		return;
	}
	if ((op & 0x0FBF0FFF) == 0x010F0000)
	{
		ArmMRS(op);
		finish();
		return;
	}
	if ((op & 0x0DB0F000) == 0x0120F000)
	{
		ArmMSR(op);
		finish();
		return;
	}
	switch ((op >> 25) & 7)
	{
		case 0:
		case 1:
			ArmDataProcessing(op);
			finish();
			return;
		case 2:
			ArmSingleTransfer(op);
			finish();
			return;
		case 3:
			if (op & 0x10)
				break; // undefined
			ArmSingleTransfer(op);
			finish();
			return;
		case 4:
			ArmBlockTransfer(op);
			finish();
			return;
		case 5: // B, BL
		{
			const s32 offset = static_cast<s32>(op << 8) >> 6;
			if (op & 0x01000000)
				m_r[14] = next;
			const u32 target = m_cur_pc + 8 + static_cast<u32>(offset);
			if (target == m_cur_pc && !(op & 0x01000000) && !(m_cpsr & FLAG_I))
				m_idle = true;
			m_r[15] = target;
			return;
		}
		case 7:
			if ((op & 0x0F000000) == 0x0F000000) // SWI
			{
				Exception(0x08, MODE_SVC, next, false);
				return;
			}
			break;
		default:
			break;
	}

	// Undefined instruction or coprocessor access.
	if (on_undefined)
		on_undefined(callback_ctx, m_cur_pc, op, false);
	Exception(0x04, MODE_UND, next, false);
}

void ARM7::ArmDataProcessing(u32 op)
{
	const u32 opcode = (op >> 21) & 0xF;
	const bool s = (op & 0x00100000) != 0;
	const u32 rn = (op >> 16) & 0xF;
	const u32 rd = (op >> 12) & 0xF;

	bool carry = (m_cpsr & FLAG_C) != 0;
	u32 op2;
	u32 rn_value;
	if (op & 0x02000000)
	{
		const u32 rot = ((op >> 8) & 0xF) * 2;
		op2 = std::rotr(op & 0xFF, static_cast<int>(rot));
		if (rot != 0)
			carry = op2 >> 31;
		rn_value = m_r[rn];
	}
	else
	{
		const u32 rm = op & 0xF;
		const u32 type = (op >> 5) & 3;
		if (op & 0x10)
		{
			// Register specified shift: the PC reads one instruction further.
			const u32 rs_value = m_r[(op >> 8) & 0xF];
			const u32 rm_value = (rm == 15) ? m_cur_pc + 12 : m_r[rm];
			op2 = ShiftReg(rm_value, type, rs_value, carry);
			rn_value = (rn == 15) ? m_cur_pc + 12 : m_r[rn];
			m_cycles++;
		}
		else
		{
			op2 = ShiftImm(m_r[rm], type, (op >> 7) & 0x1F, carry);
			rn_value = m_r[rn];
		}
	}

	const u32 c_in = (m_cpsr & FLAG_C) ? 1 : 0;
	u32 result = 0;
	bool write = true;
	bool logical = false;
	switch (opcode)
	{
		case 0x0: result = rn_value & op2; logical = true; break; // AND
		case 0x1: result = rn_value ^ op2; logical = true; break; // EOR
		case 0x2: result = AluSub(rn_value, op2, 1, s); break; // SUB
		case 0x3: result = AluSub(op2, rn_value, 1, s); break; // RSB
		case 0x4: result = AluAdd(rn_value, op2, 0, s); break; // ADD
		case 0x5: result = AluAdd(rn_value, op2, c_in, s); break; // ADC
		case 0x6: result = AluSub(rn_value, op2, c_in, s); break; // SBC
		case 0x7: result = AluSub(op2, rn_value, c_in, s); break; // RSC
		case 0x8: result = rn_value & op2; logical = true; write = false; break; // TST
		case 0x9: result = rn_value ^ op2; logical = true; write = false; break; // TEQ
		case 0xA: result = AluSub(rn_value, op2, 1, true); write = false; break; // CMP
		case 0xB: result = AluAdd(rn_value, op2, 0, true); write = false; break; // CMN
		case 0xC: result = rn_value | op2; logical = true; break; // ORR
		case 0xD: result = op2; logical = true; break; // MOV
		case 0xE: result = rn_value & ~op2; logical = true; break; // BIC
		case 0xF: result = ~op2; logical = true; break; // MVN
	}

	if (s && logical)
	{
		SetNZ(result);
		if (carry)
			m_cpsr |= FLAG_C;
		else
			m_cpsr &= ~FLAG_C;
	}

	if (write)
	{
		if (rd == 15)
		{
			if (s && HasSPSR())
			{
				SetCPSR(SPSR());
				m_r[15] = result & ((m_cpsr & FLAG_T) ? ~1u : ~3u);
			}
			else
			{
				m_r[15] = result & ~3u;
			}
		}
		else
		{
			m_r[rd] = result;
		}
	}
	else if (s && rd == 15 && HasSPSR())
	{
		// TSTP and friends (ARMv2 leftovers): copy SPSR.
		SetCPSR(SPSR());
	}
}

void ARM7::ArmMultiply(u32 op)
{
	const u32 rd = (op >> 16) & 0xF;
	const u32 rn = (op >> 12) & 0xF;
	const u32 rs = (op >> 8) & 0xF;
	const u32 rm = op & 0xF;
	u32 result = m_r[rm] * m_r[rs];
	if (op & 0x00200000)
		result += m_r[rn];
	m_r[rd] = result;
	if (op & 0x00100000)
		SetNZ(result);
	m_cycles += 2;
}

void ARM7::ArmMultiplyLong(u32 op)
{
	const u32 rdhi = (op >> 16) & 0xF;
	const u32 rdlo = (op >> 12) & 0xF;
	const u32 rs = (op >> 8) & 0xF;
	const u32 rm = op & 0xF;
	u64 result;
	if (op & 0x00400000)
		result = static_cast<u64>(static_cast<s64>(static_cast<s32>(m_r[rm])) * static_cast<s32>(m_r[rs]));
	else
		result = static_cast<u64>(m_r[rm]) * m_r[rs];
	if (op & 0x00200000)
		result += (static_cast<u64>(m_r[rdhi]) << 32) | m_r[rdlo];
	m_r[rdlo] = static_cast<u32>(result);
	m_r[rdhi] = static_cast<u32>(result >> 32);
	if (op & 0x00100000)
	{
		m_cpsr &= ~(FLAG_N | FLAG_Z);
		if (result >> 63)
			m_cpsr |= FLAG_N;
		if (result == 0)
			m_cpsr |= FLAG_Z;
	}
	m_cycles += 3;
}

void ARM7::ArmSwap(u32 op)
{
	const u32 rn = (op >> 16) & 0xF;
	const u32 rd = (op >> 12) & 0xF;
	const u32 rm = op & 0xF;
	const u32 addr = m_r[rn];
	if (op & 0x00400000)
	{
		const u32 value = m_bus.Read8(addr);
		m_bus.Write8(addr, static_cast<u8>(m_r[rm]));
		m_r[rd] = value;
	}
	else
	{
		const u32 value = ReadRotated32(addr);
		m_bus.Write32(addr & ~3u, m_r[rm]);
		m_r[rd] = value;
	}
	m_cycles += 3;
}

void ARM7::ArmHalfwordTransfer(u32 op)
{
	const bool p = (op & 0x01000000) != 0;
	const bool u = (op & 0x00800000) != 0;
	const bool imm = (op & 0x00400000) != 0;
	const bool w = (op & 0x00200000) != 0;
	const bool l = (op & 0x00100000) != 0;
	const u32 rn = (op >> 16) & 0xF;
	const u32 rd = (op >> 12) & 0xF;
	const u32 sh = (op >> 5) & 3;

	const u32 offset = imm ? (((op >> 4) & 0xF0) | (op & 0xF)) : m_r[op & 0xF];
	const u32 base = m_r[rn];
	const u32 offset_addr = u ? base + offset : base - offset;
	const u32 addr = p ? offset_addr : base;

	if (l)
	{
		u32 value;
		switch (sh)
		{
			case 1: value = ReadRotated16(addr); break; // LDRH
			case 2: value = static_cast<u32>(static_cast<s32>(static_cast<s8>(m_bus.Read8(addr)))); break; // LDRSB
			default: value = ReadSigned16(addr); break; // LDRSH
		}
		if (!p || w)
			m_r[rn] = offset_addr;
		m_r[rd] = value;
		if (rd == 15)
			m_r[15] &= ~3u;
	}
	else
	{
		// STRH (sh == 1). LDRD/STRD don't exist on ARMv4.
		const u32 value = (rd == 15) ? m_cur_pc + 12 : m_r[rd];
		m_bus.Write16(addr & ~1u, static_cast<u16>(value));
		if (!p || w)
			m_r[rn] = offset_addr;
	}
	m_cycles += 2;
}

void ARM7::ArmSingleTransfer(u32 op)
{
	const bool reg = (op & 0x02000000) != 0;
	const bool p = (op & 0x01000000) != 0;
	const bool u = (op & 0x00800000) != 0;
	const bool b = (op & 0x00400000) != 0;
	const bool w = (op & 0x00200000) != 0;
	const bool l = (op & 0x00100000) != 0;
	const u32 rn = (op >> 16) & 0xF;
	const u32 rd = (op >> 12) & 0xF;

	u32 offset;
	if (reg)
	{
		bool carry = (m_cpsr & FLAG_C) != 0;
		offset = ShiftImm(m_r[op & 0xF], (op >> 5) & 3, (op >> 7) & 0x1F, carry);
	}
	else
	{
		offset = op & 0xFFF;
	}

	const u32 base = m_r[rn];
	const u32 offset_addr = u ? base + offset : base - offset;
	const u32 addr = p ? offset_addr : base;

	if (l)
	{
		const u32 value = b ? m_bus.Read8(addr) : ReadRotated32(addr);
		if (!p || w)
			m_r[rn] = offset_addr;
		if (rd == 15)
			m_r[15] = value & ~3u;
		else
			m_r[rd] = value;
	}
	else
	{
		const u32 value = (rd == 15) ? m_cur_pc + 12 : m_r[rd];
		if (b)
			m_bus.Write8(addr, static_cast<u8>(value));
		else
			m_bus.Write32(addr & ~3u, value);
		if (!p || w)
			m_r[rn] = offset_addr;
	}
	m_cycles += 2;
}

void ARM7::ArmBlockTransfer(u32 op)
{
	const bool p = (op & 0x01000000) != 0;
	const bool u = (op & 0x00800000) != 0;
	const bool s = (op & 0x00400000) != 0;
	const bool w = (op & 0x00200000) != 0;
	const bool l = (op & 0x00100000) != 0;
	const u32 rn = (op >> 16) & 0xF;
	const u32 list = op & 0xFFFF;

	const u32 count = list ? static_cast<u32>(std::popcount(list)) : 16;
	const u32 base = m_r[rn];
	u32 addr;
	u32 new_base;
	if (u)
	{
		addr = base + (p ? 4 : 0);
		new_base = base + count * 4;
	}
	else
	{
		addr = base - count * 4 + (p ? 0 : 4);
		new_base = base - count * 4;
	}

	// S bit without PC in an LDM, or in any STM: transfer the user mode registers.
	const bool user_bank = s && !(l && (list & 0x8000));
	const u32 saved_mode = m_cpsr & 0x1F;
	if (user_bank && BankOf(saved_mode) != BANK_USR)
		SwitchMode(MODE_USR);

	bool first = true;
	for (u32 i = 0; i < 16; i++)
	{
		if (!(list & (1u << i)))
			continue;
		if (l)
		{
			// The PC is aligned at the end, after a possible switch to Thumb.
			m_r[i] = m_bus.Read32(addr & ~3u);
		}
		else
		{
			u32 value;
			if (i == 15)
				value = m_cur_pc + 12;
			else if (i == rn && !first)
				value = new_base;
			else
				value = m_r[i];
			m_bus.Write32(addr & ~3u, value);
		}
		first = false;
		addr += 4;
	}

	if (user_bank && BankOf(saved_mode) != BANK_USR)
		SwitchMode(saved_mode);

	if (w && !(l && (list & (1u << rn))))
		m_r[rn] = new_base;

	if (l && (list & 0x8000))
	{
		if (s && HasSPSR())
			SetCPSR(SPSR());
		m_r[15] &= (m_cpsr & FLAG_T) ? ~1u : ~3u;
	}

	m_cycles += count;
}

void ARM7::ArmMRS(u32 op)
{
	const u32 rd = (op >> 12) & 0xF;
	if (op & 0x00400000)
		m_r[rd] = HasSPSR() ? SPSR() : m_cpsr;
	else
		m_r[rd] = m_cpsr;
}

void ARM7::ArmMSR(u32 op)
{
	u32 value;
	if (op & 0x02000000)
		value = std::rotr(op & 0xFF, static_cast<int>(((op >> 8) & 0xF) * 2));
	else
		value = m_r[op & 0xF];

	u32 mask = 0;
	if (op & 0x00080000)
		mask |= 0xFF000000u;
	if (op & 0x00010000)
		mask |= 0x000000FFu;

	if (op & 0x00400000)
	{
		if (HasSPSR())
			SPSR() = (SPSR() & ~mask) | (value & mask);
	}
	else
	{
		if ((m_cpsr & 0x1F) == MODE_USR)
			mask &= 0xFF000000u;
		SetCPSR((m_cpsr & ~mask) | (value & mask));
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Thumb
// ---------------------------------------------------------------------------------------------------------------------

void ARM7::ExecuteThumb(u16 op)
{
	// m_r[15] is already the next instruction (cur + 2); the visible PC is cur + 4.
	const u32 pc = m_cur_pc + 4;
	auto reg = [&](u32 n) -> u32 { return (n == 15) ? pc : m_r[n]; };

	switch (op >> 13)
	{
		case 0:
		{
			if ((op & 0x1800) == 0x1800) // add/subtract
			{
				const u32 rd = op & 7;
				const u32 rs = (op >> 3) & 7;
				const u32 operand = (op & 0x0400) ? ((op >> 6) & 7) : m_r[(op >> 6) & 7];
				if (op & 0x0200)
					m_r[rd] = AluSub(m_r[rs], operand, 1, true);
				else
					m_r[rd] = AluAdd(m_r[rs], operand, 0, true);
			}
			else // move shifted register
			{
				const u32 rd = op & 7;
				const u32 rs = (op >> 3) & 7;
				bool carry = (m_cpsr & FLAG_C) != 0;
				const u32 result = ShiftImm(m_r[rs], (op >> 11) & 3, (op >> 6) & 0x1F, carry);
				m_r[rd] = result;
				SetNZ(result);
				if (carry)
					m_cpsr |= FLAG_C;
				else
					m_cpsr &= ~FLAG_C;
			}
			return;
		}
		case 1: // mov/cmp/add/sub immediate
		{
			const u32 rd = (op >> 8) & 7;
			const u32 imm = op & 0xFF;
			switch ((op >> 11) & 3)
			{
				case 0: m_r[rd] = imm; SetNZ(imm); break;
				case 1: AluSub(m_r[rd], imm, 1, true); break;
				case 2: m_r[rd] = AluAdd(m_r[rd], imm, 0, true); break;
				case 3: m_r[rd] = AluSub(m_r[rd], imm, 1, true); break;
			}
			return;
		}
		case 2:
		{
			if ((op & 0xFC00) == 0x4000) // ALU operations
			{
				const u32 rd = op & 7;
				const u32 rs_value = m_r[(op >> 3) & 7];
				const u32 rd_value = m_r[rd];
				const u32 c_in = (m_cpsr & FLAG_C) ? 1 : 0;
				bool carry = c_in != 0;
				u32 result;
				switch ((op >> 6) & 0xF)
				{
					case 0x0: result = rd_value & rs_value; SetNZ(result); m_r[rd] = result; break; // AND
					case 0x1: result = rd_value ^ rs_value; SetNZ(result); m_r[rd] = result; break; // EOR
					case 0x2: // LSL
					case 0x3: // LSR
					case 0x4: // ASR
					case 0x7: // ROR
					{
						static constexpr u32 types[8] = {0, 0, 0, 1, 2, 0, 0, 3};
						result = ShiftReg(rd_value, types[(op >> 6) & 0xF], rs_value, carry);
						SetNZ(result);
						if (carry)
							m_cpsr |= FLAG_C;
						else
							m_cpsr &= ~FLAG_C;
						m_r[rd] = result;
						m_cycles++;
						break;
					}
					case 0x5: m_r[rd] = AluAdd(rd_value, rs_value, c_in, true); break; // ADC
					case 0x6: m_r[rd] = AluSub(rd_value, rs_value, c_in, true); break; // SBC
					case 0x8: SetNZ(rd_value & rs_value); break; // TST
					case 0x9: m_r[rd] = AluSub(0, rs_value, 1, true); break; // NEG
					case 0xA: AluSub(rd_value, rs_value, 1, true); break; // CMP
					case 0xB: AluAdd(rd_value, rs_value, 0, true); break; // CMN
					case 0xC: result = rd_value | rs_value; SetNZ(result); m_r[rd] = result; break; // ORR
					case 0xD: result = rd_value * rs_value; SetNZ(result); m_r[rd] = result; m_cycles += 2; break; // MUL
					case 0xE: result = rd_value & ~rs_value; SetNZ(result); m_r[rd] = result; break; // BIC
					case 0xF: result = ~rs_value; SetNZ(result); m_r[rd] = result; break; // MVN
				}
				return;
			}
			if ((op & 0xFC00) == 0x4400) // hi register operations, BX
			{
				const u32 rd = (op & 7) | ((op >> 4) & 8);
				const u32 rs = (op >> 3) & 0xF;
				const u32 rs_value = reg(rs);
				switch ((op >> 8) & 3)
				{
					case 0: // ADD
					{
						const u32 result = reg(rd) + rs_value;
						if (rd == 15)
							m_r[15] = result & ~1u;
						else
							m_r[rd] = result;
						break;
					}
					case 1: // CMP
						AluSub(reg(rd), rs_value, 1, true);
						break;
					case 2: // MOV
						if (rd == 15)
							m_r[15] = rs_value & ~1u;
						else
							m_r[rd] = rs_value;
						break;
					case 3: // BX
						BranchExchange(rs_value);
						break;
				}
				return;
			}
			if ((op & 0xF800) == 0x4800) // LDR pc-relative
			{
				const u32 addr = (pc & ~2u) + ((op & 0xFF) << 2);
				m_r[(op >> 8) & 7] = m_bus.Read32(addr);
				m_cycles += 2;
				return;
			}
			// load/store with register offset
			const u32 rd = op & 7;
			const u32 addr = m_r[(op >> 3) & 7] + m_r[(op >> 6) & 7];
			if (op & 0x0200) // sign-extended byte/halfword
			{
				switch ((op >> 10) & 3)
				{
					case 0: m_bus.Write16(addr & ~1u, static_cast<u16>(m_r[rd])); break; // STRH
					case 1: m_r[rd] = static_cast<u32>(static_cast<s32>(static_cast<s8>(m_bus.Read8(addr)))); break; // LDSB
					case 2: m_r[rd] = ReadRotated16(addr); break; // LDRH
					case 3: m_r[rd] = ReadSigned16(addr); break; // LDSH
				}
			}
			else
			{
				switch ((op >> 10) & 3)
				{
					case 0: m_bus.Write32(addr & ~3u, m_r[rd]); break; // STR
					case 1: m_bus.Write8(addr, static_cast<u8>(m_r[rd])); break; // STRB
					case 2: m_r[rd] = ReadRotated32(addr); break; // LDR
					case 3: m_r[rd] = m_bus.Read8(addr); break; // LDRB
				}
			}
			m_cycles += 2;
			return;
		}
		case 3: // load/store with immediate offset
		{
			const u32 rd = op & 7;
			const u32 base = m_r[(op >> 3) & 7];
			const u32 imm = (op >> 6) & 0x1F;
			if (op & 0x1000) // byte
			{
				const u32 addr = base + imm;
				if (op & 0x0800)
					m_r[rd] = m_bus.Read8(addr);
				else
					m_bus.Write8(addr, static_cast<u8>(m_r[rd]));
			}
			else
			{
				const u32 addr = base + imm * 4;
				if (op & 0x0800)
					m_r[rd] = ReadRotated32(addr);
				else
					m_bus.Write32(addr & ~3u, m_r[rd]);
			}
			m_cycles += 2;
			return;
		}
		case 4:
		{
			if (!(op & 0x1000)) // load/store halfword
			{
				const u32 rd = op & 7;
				const u32 addr = m_r[(op >> 3) & 7] + ((op >> 6) & 0x1F) * 2;
				if (op & 0x0800)
					m_r[rd] = ReadRotated16(addr);
				else
					m_bus.Write16(addr & ~1u, static_cast<u16>(m_r[rd]));
			}
			else // SP-relative load/store
			{
				const u32 rd = (op >> 8) & 7;
				const u32 addr = m_r[13] + (op & 0xFF) * 4;
				if (op & 0x0800)
					m_r[rd] = ReadRotated32(addr);
				else
					m_bus.Write32(addr & ~3u, m_r[rd]);
			}
			m_cycles += 2;
			return;
		}
		case 5:
		{
			if (!(op & 0x1000)) // load address
			{
				const u32 rd = (op >> 8) & 7;
				const u32 imm = (op & 0xFF) * 4;
				m_r[rd] = (op & 0x0800) ? m_r[13] + imm : (pc & ~2u) + imm;
				return;
			}
			if ((op & 0xFF00) == 0xB000) // add offset to SP
			{
				const u32 imm = (op & 0x7F) * 4;
				m_r[13] = (op & 0x80) ? m_r[13] - imm : m_r[13] + imm;
				return;
			}
			if ((op & 0xF600) == 0xB400) // push/pop
			{
				const u32 list = op & 0xFF;
				const bool extra = (op & 0x0100) != 0;
				const u32 count = static_cast<u32>(std::popcount(list)) + (extra ? 1 : 0);
				if (op & 0x0800) // POP
				{
					u32 addr = m_r[13];
					for (u32 i = 0; i < 8; i++)
					{
						if (list & (1u << i))
						{
							m_r[i] = m_bus.Read32(addr);
							addr += 4;
						}
					}
					if (extra)
					{
						// ARMv4T: no interworking on POP {pc}.
						m_r[15] = m_bus.Read32(addr) & ~1u;
						addr += 4;
					}
					m_r[13] = addr;
				}
				else // PUSH
				{
					u32 addr = m_r[13] - count * 4;
					m_r[13] = addr;
					for (u32 i = 0; i < 8; i++)
					{
						if (list & (1u << i))
						{
							m_bus.Write32(addr, m_r[i]);
							addr += 4;
						}
					}
					if (extra)
						m_bus.Write32(addr, m_r[14]);
				}
				m_cycles += count;
				return;
			}
			break; // undefined
		}
		case 6:
		{
			if (!(op & 0x1000)) // multiple load/store
			{
				const u32 rb = (op >> 8) & 7;
				const u32 list = op & 0xFF;
				u32 addr = m_r[rb];
				const u32 count = list ? static_cast<u32>(std::popcount(list)) : 0;
				const u32 new_base = addr + count * 4;
				bool first = true;
				for (u32 i = 0; i < 8; i++)
				{
					if (!(list & (1u << i)))
						continue;
					if (op & 0x0800)
						m_r[i] = m_bus.Read32(addr & ~3u);
					else
						m_bus.Write32(addr & ~3u, (i == rb && !first) ? new_base : m_r[i]);
					first = false;
					addr += 4;
				}
				if (!((op & 0x0800) && (list & (1u << rb))))
					m_r[rb] = new_base;
				m_cycles += count;
				return;
			}
			const u32 cond = (op >> 8) & 0xF;
			if (cond == 0xF) // SWI
			{
				Exception(0x08, MODE_SVC, m_cur_pc + 2, false);
				return;
			}
			if (cond == 0xE)
				break; // undefined
			if (CheckCondition(cond))
			{
				const s32 offset = static_cast<s32>(static_cast<s8>(op & 0xFF)) * 2;
				m_r[15] = pc + static_cast<u32>(offset);
			}
			return;
		}
		case 7:
		{
			switch ((op >> 11) & 3)
			{
				case 0: // B
				{
					const s32 offset = static_cast<s32>(static_cast<u32>(op) << 21) >> 20;
					const u32 target = pc + static_cast<u32>(offset);
					if (target == m_cur_pc && !(m_cpsr & FLAG_I))
						m_idle = true;
					m_r[15] = target;
					return;
				}
				case 2: // BL, first half
				{
					const s32 offset = static_cast<s32>(static_cast<u32>(op) << 21) >> 9;
					m_r[14] = pc + static_cast<u32>(offset);
					return;
				}
				case 3: // BL, second half
				{
					const u32 target = m_r[14] + ((op & 0x7FF) << 1);
					m_r[14] = (m_cur_pc + 2) | 1;
					m_r[15] = target & ~1u;
					return;
				}
				default:
					break; // BLX is ARMv5
			}
			break;
		}
	}

	if (on_undefined)
		on_undefined(callback_ctx, m_cur_pc, op, true);
	Exception(0x04, MODE_UND, m_cur_pc + 2, false);
}

// ---------------------------------------------------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------------------------------------------------

void ARM7::GetState(State& s) const
{
	std::memcpy(s.r, m_r, sizeof(m_r));
	s.cpsr = m_cpsr;
	std::memcpy(s.spsr, m_spsr, sizeof(m_spsr));
	std::memcpy(s.bank_r13, m_bank_r13, sizeof(m_bank_r13));
	std::memcpy(s.bank_r14, m_bank_r14, sizeof(m_bank_r14));
	std::memcpy(s.fiq_r8_12, m_fiq_r8_12, sizeof(m_fiq_r8_12));
	std::memcpy(s.usr_r8_12, m_usr_r8_12, sizeof(m_usr_r8_12));
	s.irq_line = m_irq_line;
	s.fiq_line = m_fiq_line;
}

void ARM7::SetState(const State& s)
{
	std::memcpy(m_r, s.r, sizeof(m_r));
	m_cpsr = s.cpsr;
	std::memcpy(m_spsr, s.spsr, sizeof(m_spsr));
	std::memcpy(m_bank_r13, s.bank_r13, sizeof(m_bank_r13));
	std::memcpy(m_bank_r14, s.bank_r14, sizeof(m_bank_r14));
	std::memcpy(m_fiq_r8_12, s.fiq_r8_12, sizeof(m_fiq_r8_12));
	std::memcpy(m_usr_r8_12, s.usr_r8_12, sizeof(m_usr_r8_12));
	m_irq_line = s.irq_line;
	m_fiq_line = s.fiq_line;
	m_idle = false;
}

void ARM7::DoState(StateStream& s)
{
	s.Marker(0x41524D37); // "ARM7"
	s.Do(m_r);
	s.Do(m_cpsr);
	s.Do(m_spsr);
	s.Do(m_bank_r13);
	s.Do(m_bank_r14);
	s.Do(m_fiq_r8_12);
	s.Do(m_usr_r8_12);
	s.Do(m_irq_line);
	s.Do(m_fiq_line);
	s.Do(m_idle);
	s.Do(m_cycles);
	s.Do(m_total_cycles);
}
