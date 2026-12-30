// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

// Interpreter for the ARM7TDMI (ARMv4T, ARM and Thumb, little endian, no coprocessors) of the "Dragon" MechaCon.
// Needs proper testing: it was only checked with the MechaCon firmware.

namespace Mecha
{
	class StateStream;

	class ARMBus
	{
	public:
		virtual ~ARMBus() = default;
		virtual u8 Read8(u32 addr) = 0;
		virtual u16 Read16(u32 addr) = 0;
		virtual u32 Read32(u32 addr) = 0;
		virtual void Write8(u32 addr, u8 value) = 0;
		virtual void Write16(u32 addr, u16 value) = 0;
		virtual void Write32(u32 addr, u32 value) = 0;
	};

	class ARM7
	{
	public:
		enum Mode : u32
		{
			MODE_USR = 0x10,
			MODE_FIQ = 0x11,
			MODE_IRQ = 0x12,
			MODE_SVC = 0x13,
			MODE_ABT = 0x17,
			MODE_UND = 0x1B,
			MODE_SYS = 0x1F,
		};

		static constexpr u32 FLAG_N = 1u << 31;
		static constexpr u32 FLAG_Z = 1u << 30;
		static constexpr u32 FLAG_C = 1u << 29;
		static constexpr u32 FLAG_V = 1u << 28;
		static constexpr u32 FLAG_I = 1u << 7;
		static constexpr u32 FLAG_F = 1u << 6;
		static constexpr u32 FLAG_T = 1u << 5;

		explicit ARM7(ARMBus& bus);

		void Reset();

		// Runs instructions until at least `cycles` cycles have passed (one cycle per instruction, plus memory
		// cycles for multiple transfers). Returns the cycles used.
		s32 Run(s32 cycles);
		// Executes one instruction (or takes a pending interrupt).
		void Step();

		// Interrupt request lines, level sensitive.
		void SetIRQ(bool level) { m_irq_line = level; }
		void SetFIQ(bool level) { m_fiq_line = level; }

		// The current PC (address of the next instruction).
		u32 GetPC() const { return m_r[15]; }
		u32 GetReg(int n) const { return m_r[n]; }
		void SetReg(int n, u32 value) { m_r[n] = value; }
		u32 GetCPSR() const { return m_cpsr; }
		bool IsThumb() const { return (m_cpsr & FLAG_T) != 0; }

		// An idle loop (branch to itself with interrupts enabled) was found: the caller can skip time.
		bool IsIdle() const { return m_idle; }

		u64 GetCycles() const { return m_total_cycles; }

		// The PCs of the last instructions, oldest first, for debugging.
		static constexpr u32 HISTORY = 64;
		void GetHistory(u32* out) const
		{
			for (u32 i = 0; i < HISTORY; i++)
				out[i] = m_history[(m_history_pos + i) % HISTORY];
		}

		// Callback for undefined instructions etc., for debugging.
		void (*on_undefined)(void* ctx, u32 pc, u32 opcode, bool thumb) = nullptr;
		void* callback_ctx = nullptr;

		// Save state.
		struct State
		{
			u32 r[16];
			u32 cpsr;
			u32 spsr[6];
			u32 bank_r13[6];
			u32 bank_r14[6];
			u32 fiq_r8_12[5];
			u32 usr_r8_12[5];
			u8 irq_line;
			u8 fiq_line;
		};
		void GetState(State& s) const;
		void SetState(const State& s);
		void DoState(StateStream& s);

	private:
		enum Bank
		{
			BANK_USR = 0,
			BANK_FIQ,
			BANK_IRQ,
			BANK_SVC,
			BANK_ABT,
			BANK_UND,
		};

		static int BankOf(u32 mode);
		void SwitchMode(u32 new_mode);
		void SetCPSR(u32 value);
		u32& SPSR();
		bool HasSPSR() const;
		void Exception(u32 vector, u32 mode, u32 return_addr, bool disable_fiq);

		bool CheckCondition(u32 cond) const;
		void SetNZ(u32 result);

		// Branch: writes PC, `thumb` selects the state of the target.
		void BranchTo(u32 addr) { m_r[15] = addr; }
		void BranchExchange(u32 addr);

		void ExecuteARM(u32 op);
		void ExecuteThumb(u16 op);

		void ArmDataProcessing(u32 op);
		void ArmMultiply(u32 op);
		void ArmMultiplyLong(u32 op);
		void ArmSwap(u32 op);
		void ArmHalfwordTransfer(u32 op);
		void ArmSingleTransfer(u32 op);
		void ArmBlockTransfer(u32 op);
		void ArmMRS(u32 op);
		void ArmMSR(u32 op);

		u32 ShiftImm(u32 value, u32 type, u32 amount, bool& carry) const;
		u32 ShiftReg(u32 value, u32 type, u32 amount, bool& carry) const;

		u32 ReadRotated32(u32 addr);
		u32 ReadRotated16(u32 addr);
		u32 ReadSigned16(u32 addr);

		u32 AluAdd(u32 a, u32 b, u32 carry_in, bool set_flags);
		u32 AluSub(u32 a, u32 b, u32 carry_in, bool set_flags);

		ARMBus& m_bus;

		u32 m_r[16] = {};
		u32 m_cpsr = 0;
		u32 m_spsr[6] = {};
		u32 m_bank_r13[6] = {};
		u32 m_bank_r14[6] = {};
		u32 m_fiq_r8_12[5] = {};
		u32 m_usr_r8_12[5] = {};

		bool m_irq_line = false;
		bool m_fiq_line = false;
		bool m_idle = false;

		s32 m_cycles = 0;
		u64 m_total_cycles = 0;
		// PC of the instruction being executed (for idle detection and debugging).
		u32 m_cur_pc = 0;
		u32 m_history[HISTORY] = {};
		u32 m_history_pos = 0;
	};
} // namespace Mecha
