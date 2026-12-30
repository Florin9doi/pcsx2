// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <string>

// Interpreter for Sony's SPC970, the 16-bit core of the MechaCon of firmware 1.xx-3.xx (CXP101064, CXP102064,
// CXP103049). Little endian, byte aligned instructions of 1-9 bytes, a 24-bit address space.
//
// There is no documentation. The encoding follows DiscoStarslayer's Ghidra SLEIGH specification (ghidra-spc970)
// and zecoxao's mechadec, the semantics follow them too where the firmware doesn't say otherwise. It resembles the
// Hitachi H8/500: RW0-RW3 address through the page DP, RW4/RW5 through EP and FP/SP through the stack page TP,
// PJSR/PRTS push and pop the code page. Things nobody has confirmed are marked "guess" and need proper testing.

namespace Mecha
{
	class StateStream;

	class SPC970Bus
	{
	public:
		virtual ~SPC970Bus() = default;
		virtual u8 Read8(u32 addr) = 0;
		virtual void Write8(u32 addr, u8 value) = 0;
		// Words are little endian and may be unaligned.
		virtual u16 Read16(u32 addr) { return Read8(addr) | (Read8((addr + 1) & 0xFFFFFF) << 8); }
		virtual void Write16(u32 addr, u16 value)
		{
			Write8(addr, static_cast<u8>(value));
			Write8((addr + 1) & 0xFFFFFF, static_cast<u8>(value >> 8));
		}
		// Instruction fetch, may be faster than Read8.
		virtual u8 Fetch8(u32 addr) { return Read8(addr); }
		// Called when the CPU takes the interrupt whose vector entry is at `vector` (sources cleared by hardware).
		virtual void InterruptTaken(u32 vector) {}
	};

	class SPC970
	{
	public:
		// PSW: IM[15:13] BCR[12:8] S I - - M V X Z. X is the carry; after a subtraction it is set when there was
		// no borrow (like the 6502).
		static constexpr u16 PSW_Z = 1 << 0;
		static constexpr u16 PSW_X = 1 << 1;
		static constexpr u16 PSW_V = 1 << 2;
		static constexpr u16 PSW_M = 1 << 3;
		static constexpr u16 PSW_I = 1 << 6;
		static constexpr u16 PSW_S = 1 << 7;
		static constexpr u16 PSW_CCR = 0x00FF;

		// Control registers by their encoding: 0 UTP, 1 DP, 2 EP, 3 TP (STP), 4 CCR, 5 PSW, 6 IM, 7 BCR.
		enum Ctrl : u8
		{
			CTRL_UTP,
			CTRL_DP,
			CTRL_EP,
			CTRL_TP,
			CTRL_CCR,
			CTRL_PSW,
			CTRL_IM,
			CTRL_BCR,
		};

		static constexpr u32 NUM_BANKS = 32;
		static constexpr u32 VECTOR_BASE = 0xFFFF00;
		static constexpr u32 RESET_VECTOR = 0xFFFFFC;

		explicit SPC970(SPC970Bus& bus);

		void Reset();

		// Executes one instruction (or takes a pending interrupt). Returns the cycles it took.
		u32 Step();

		// Vector n is the 4-byte entry at 0xFFFFFC - 4n (reset 0, interrupts 24-54, TRAPA #n uses n).
		static constexpr u32 VectorAddress(u32 n) { return (RESET_VECTOR - 4 * n) & 0xFFFFFF; }

		// Interrupt request: `vector` is the address of its 4-byte entry, `level` its priority (1-7). It is taken
		// when interrupts are enabled (I) and the level is above the mask IM. The board keeps the request until the
		// source is acknowledged in its own registers, call again after every change.
		void SetInterruptRequest(u32 vector, u8 level)
		{
			m_irq_vector = vector;
			m_irq_level = level;
		}
		bool AcceptsInterrupt(u8 level) const { return (m_psw & PSW_I) && level > (m_psw >> 13); }

		u32 GetPC() const { return m_pc; }
		void SetPC(u32 pc) { m_pc = pc & 0xFFFFFF; }
		u16 GetPSW() const { return m_psw; }
		u16 GetReg(int n) const { return m_r[n & 7]; }
		void SetReg(int n, u16 value) { m_r[n & 7] = value; }
		u8 GetCtrl(int n) const;
		bool IsSleeping() const { return m_sleeping; }
		void WakeUp() { m_sleeping = false; }
		bool HasCrashed() const { return m_crashed; }
		// A branch to itself: the caller can skip time until the next interrupt.
		bool IsIdle() const { return m_idle; }
		u64 GetCycles() const { return m_total_cycles; }

		// The addresses of the last instructions, oldest first.
		static constexpr u32 HISTORY = 64;
		void GetHistory(u32* out) const
		{
			for (u32 i = 0; i < HISTORY; i++)
				out[i] = m_history[(m_history_pos + i) % HISTORY];
		}

		// Disassembles one instruction at `addr`, returns its size (at least 1).
		static u32 Disassemble(SPC970Bus& bus, u32 addr, std::string* text);

		// Control flow and absolute addresses of one instruction, for analysis tools.
		enum Flow : u8
		{
			FLOW_NORMAL,
			FLOW_BRANCH, // conditional, falls through
			FLOW_JUMP,
			FLOW_CALL,
			FLOW_INDIRECT,
			FLOW_INDIRECT_CALL,
			FLOW_END, // return, sleep, undefined
		};
		struct InsnInfo
		{
			bool valid = false;
			u8 flow = FLOW_NORMAL;
			u8 width = 2;
			u8 nabs = 0;
			u32 size = 1;
			u32 target = 0;
			u32 abs[3] = {};
			bool abs_dp[3] = {}; // the address is in the page DP
			const char* name = "";
		};
		static void Analyze(SPC970Bus& bus, u32 addr, InsnInfo& info);
		std::string DumpRegisters() const;

		// Optional log sink (printf style); defaults to the PCSX2 console.
		void (*log_func)(const char* msg) = nullptr;

		struct State;
		void SaveState(State& s) const;
		void LoadState(const State& s);
		// Everything for a save state (the State above leaves out the interrupt request and the idle flags).
		void DoState(StateStream& s);

	private:
		struct Operand;
		struct Insn;
		struct Loc;

		static bool Decode(SPC970Bus& bus, u32 addr, Insn& in);

		Loc Resolve(const Operand& op, int width);
		u32 ReadLoc(const Loc& l, int width);
		void WriteLoc(const Loc& l, int width, u32 value);

		u32 ReadReg(int n, int width) const;
		void WriteReg(int n, int width, u32 value);
		u32 Pointer(int n) const;
		void SetCtrl(int n, u16 value);
		void SetPSW(u16 psw);
		// The page of the stack: TP in supervisor mode, UTP in user mode (guess).
		u32 StackPage() const { return (m_psw & PSW_S) ? m_tp : m_utp; }
		u16& UserSP() { return (m_psw & PSW_S) ? m_other_sp : m_r[7]; }

		void Push16(u16 value);
		u16 Pop16();
		void Execute(const Insn& in);
		u32 BitNumber(const Insn& in, int width) const;
		void TakeInterrupt(u32 vector, u8 level);
		bool Condition(int cc) const;
		void SetNZ(u32 value, int width);
		void SetFlag(u16 flag, bool on) { m_psw = on ? (m_psw | flag) : (m_psw & ~flag); }
		bool Flag(u16 flag) const { return (m_psw & flag) != 0; }
		void Log(const char* fmt, ...);

		SPC970Bus& m_bus;

		// RW0-RW5, FP (RW6) and SP (RW7) in use. RW0-FP and USP of the other banks (BCR) are in m_banks, SP of
		// the other mode (USP in supervisor mode, SSP in user mode) in m_other_sp.
		u16 m_r[8] = {};
		u16 m_banks[NUM_BANKS][8] = {};
		u32 m_bank = 0;
		u16 m_other_sp = 0;
		u32 m_pc = 0;
		u16 m_psw = 0;
		u8 m_dp = 0, m_ep = 0, m_tp = 0, m_utp = 0;

		u32 m_irq_vector = 0;
		u8 m_irq_level = 0;

		bool m_sleeping = false;
		bool m_crashed = false;
		bool m_idle = false;
		u64 m_total_cycles = 0;

		u32 m_history[HISTORY] = {};
		u32 m_history_pos = 0;
		u32 m_unknown_logged = 0;
	};

	struct SPC970::State
	{
		u16 r[8];
		u16 banks[NUM_BANKS][8];
		u8 bank;
		u32 pc;
		u16 psw;
		u8 dp, ep, tp, utp;
		u16 other_sp;
		u8 sleeping;
		u64 total_cycles;
	};
} // namespace Mecha
