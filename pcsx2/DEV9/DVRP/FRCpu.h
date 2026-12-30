// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

// Interpreter for the Fujitsu FR CPU core (FR30/FR60 instruction set) of the MB91301 on the DVRP board of the PSX.
// Big endian, 16-bit instructions, delay slots for the ":d" branches. Semantics follow binutils cpu/fr30.cpu and the
// FR family programming manual. Needs proper testing: only the instructions of the DVRP firmware were checked.

namespace DVRP
{
	class FRBus
	{
	public:
		virtual ~FRBus() = default;
		virtual u8 Read8(u32 addr) = 0;
		virtual u16 Read16(u32 addr) = 0;
		virtual u32 Read32(u32 addr) = 0;
		virtual void Write8(u32 addr, u8 value) = 0;
		virtual void Write16(u32 addr, u16 value) = 0;
		virtual void Write32(u32 addr, u32 value) = 0;
		// Instruction fetch, big endian halfword.
		virtual u16 Fetch16(u32 addr) = 0;
	};

	class FRCpu
	{
	public:
		enum : u32
		{
			VEC_RESET = 0,
			VEC_MODE = 1,
			VEC_COPROC_ABSENT = 7,
			VEC_COPROC_ERROR = 8,
			VEC_INTE = 9,
			VEC_UNDEFINED = 14,
			VEC_NMI = 15,
		};

		explicit FRCpu(FRBus& bus);

		// Hardware reset: TBR, ILM and the flags get their reset values, PC comes from the reset vector.
		void Reset();
		// Starts at an address instead of the reset vector (the firmware is loaded by an HLE boot loader).
		void ResetTo(u32 pc);

		// Runs until at least `cycles` cycles have passed. Returns the cycles that were run.
		s32 Run(s32 cycles);

		// Interrupt request from the interrupt controller: the most urgent pending source.
		// level 31 (or above) means none. Checked before every instruction.
		void SetInterruptRequest(u32 vector, u32 level)
		{
			m_irq_vector = vector;
			m_irq_level = level;
		}

		u32 GetPC() const { return m_pc; }
		u32 GetReg(u32 i) const { return m_r[i & 15]; }
		u32 GetPS() const;
		u32 GetDedicated(u32 i) const;
		u64 GetCycles() const { return m_cycles; }
		u32 GetILM() const { return m_ilm; }

		// Trace: when set, called before every instruction.
		void (*trace_hook)(void* opaque, u32 pc) = nullptr;
		void* trace_opaque = nullptr;
		// Called for undefined instructions (before the exception is taken).
		void (*undefined_hook)(void* opaque, u32 pc, u16 opcode) = nullptr;

		struct State
		{
			u32 r[16];
			u32 pc;
			u32 tbr, rp, ssp, usp, mdh, mdl;
			u32 ps;
			u64 cycles;
		};
		void GetState(State& st) const;
		void SetState(const State& st);

	private:
		void SetPS(u32 ps);
		void SetCCR(u8 ccr);
		u8 GetCCR() const;
		void SetS(bool s);
		void SetDedicated(u32 i, u32 value);

		void Exception(u32 vector, u32 return_pc);
		void Execute();
		void ExecuteDelaySlot();
		bool Condition(u32 cc) const;

		u32 Add(u32 a, u32 b, u32 carry_in);
		u32 Sub(u32 a, u32 b, u32 carry_in);
		void SetNZ(u32 v)
		{
			m_n = (v >> 31) & 1;
			m_z = (v == 0);
		}

		FRBus& m_bus;

		u32 m_r[16] = {}; // r15 is the stack pointer of the current mode (SSP when S = 0, USP when S = 1)
		u32 m_pc = 0;
		u32 m_tbr = 0, m_rp = 0, m_ssp = 0, m_usp = 0, m_mdh = 0, m_mdl = 0; // the active one of SSP/USP is r15
		u8 m_c = 0, m_v = 0, m_z = 0, m_n = 0, m_i = 0, m_s = 0;
		u8 m_t = 0, m_d0 = 0, m_d1 = 0;
		u8 m_ilm = 0;

		u32 m_irq_vector = 0;
		u32 m_irq_level = 31;

		u64 m_cycles = 0;
		s32 m_cycles_left = 0;
		bool m_in_delay_slot = false;
	};
} // namespace DVRP
