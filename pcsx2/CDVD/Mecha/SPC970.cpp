// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CDVD/Mecha/SPC970.h"
#include "CDVD/Mecha/MechaBoard.h"

#ifndef MECHA_STANDALONE
#include "common/Console.h"
#endif

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <utility>

using namespace Mecha;

// The encoding is a prefix machine: the first byte usually gives an addressing mode (without a width) and selects
// the table which decodes the next byte, which gives the operation and the width. Two prefixes give memory to
// memory forms. Table numbers follow ghidra-spc970: 1 first byte, 2 general operand, 3 immediate, 4 register
// (shift counts, MUL/DIV, control registers), 5 after F3, 6 two operands, 7 long and bit 8-15 operations after
// table 2's E2, 8 long immediates after table 3's E2/E7.

namespace
{
	// Insn::bit of a bit operation whose bit number is in a register.
	constexpr u8 BIT_IN_REG = 0x80;

	enum Op : u8
	{
		OP_INVALID,
		// ALU, in the order of their encoding (table 2/3 bits 4-6).
		OP_XOR,
		OP_OR,
		OP_AND,
		OP_SUBX,
		OP_ADDX,
		OP_SUB,
		OP_ADD,
		OP_CMP,
		// Bit operations, in the order of their encoding.
		OP_BXOR,
		OP_BOR,
		OP_BAND,
		OP_BNOT,
		OP_BSET,
		OP_BCLR,
		OP_BLD,
		OP_BST,
		// Shifts by one (or by a register in table 4), in the order of their encoding.
		OP_SHAL,
		OP_SHAR,
		OP_SHLL,
		OP_SHLR,
		OP_ROTL,
		OP_ROTR,
		OP_SHXL,
		OP_SHXR,
		OP_MOV,
		OP_BCC,
		OP_BBC,
		OP_BBS,
		OP_DBNZ,
		OP_JSR,
		OP_JMP,
		OP_PJSR,
		OP_PJMP,
		OP_RTS,
		OP_PRTS,
		OP_REIT,
		OP_TJSR,
		OP_TRAPA,
		OP_TRAPE,
		OP_LINK,
		OP_UNLK,
		OP_LDM,
		OP_STM,
		OP_EI,
		OP_DI,
		OP_NOP,
		OP_NOT,
		OP_SWAP,
		OP_NEG,
		OP_PUSHA,
		OP_PUSH,
		OP_INC,
		OP_DEC,
		OP_MULU,
		OP_DIVU,
		OP_MUL,
		OP_DIV,
		OP_MOVTOUSP,
		OP_MOVFROMUSP,
		OP_XORC,
		OP_LDCTX,
		OP_MOVC, // o[0] -> control register o[1]
		OP_MOVCFROM, // control register o[0] -> o[1]
		OP_ANDC,
		OP_ORC,
		OP_POPC,
		OP_PUSHC,
		OP_SLEEP,
		OP_STOP,
		OP_DADDX,
		OP_DSUBX,
		OP_XCH,
		OP_MOVA,
		OP_MOVX,
		OP_MOVXU,
		OP_COUNT
	};

	constexpr const char* OP_NAMES[OP_COUNT] = {"???", "XOR", "OR", "AND", "SUBX", "ADDX", "SUB", "ADD", "CMP", "BXOR",
		"BOR", "BAND", "BNOT", "BSET", "BCLR", "BLD", "BST", "SHAL", "SHAR", "SHLL", "SHLR", "ROTL", "ROTR", "SHXL", "SHXR",
		"MOV", "B", "BBC", "BBS", "DBNZ", "JSR", "JMP", "PJSR", "PJMP", "RTS", "PRTS", "REIT", "TJSR", "TRAPA", "TRAPE",
		"LINK", "UNLK", "LDM", "STM", "EI", "DI", "NOP", "NOT", "SWAP", "NEG", "PUSHA", "PUSH", "INC", "DEC", "MULU",
		"DIVU", "MUL", "DIV", "MOV", "MOV", "XORC", "LDCTX", "MOVC", "MOVC", "ANDC", "ORC", "POPC", "PUSHC", "SLEEP",
		"STOP", "DADDX", "DSUBX", "XCH", "MOVA", "MOVX", "MOVXU"};

	constexpr const char* CC_NAMES[16] = {
		"RA", "RN", "HI", "LS", "XC", "XS", "NE", "EQ", "VC", "VS", "MC", "MS", "GE", "LT", "GT", "LE"};
	constexpr const char* CTRL_NAMES[8] = {"UTP", "DP", "EP", "TP", "CCR", "PSW", "IM", "BCR"};

	enum Mode : u8
	{
		M_NONE,
		M_REG, // register `reg` at the width of the operation
		M_CTRL, // control register `reg`
		M_IMM, // `value`
		M_ABS, // `value` is the address (24 bits)
		M_ABS16, // `value` in the page DP
		M_IO, // short I/O address `value` (8 bits)
		M_DISP, // @(disp, reg)
		M_IND, // @(reg)
		M_PREDEC, // @(-reg)
		M_POSTINC, // @(reg+)
		M_POP, // @(SP+)
		M_CODE, // branch target `value`
		M_LIST, // register list `value` (bit n = RWn)
	};

	constexpr u32 Mask(int width) { return width == 1 ? 0xFFu : width == 2 ? 0xFFFFu : 0xFFFFFFFFu; }
	constexpr u32 SignBit(int width) { return width == 1 ? 0x80u : width == 2 ? 0x8000u : 0x80000000u; }
	constexpr s32 SignExtend(u32 v, int width)
	{
		return width == 1 ? static_cast<s8>(v) : width == 2 ? static_cast<s16>(v) : static_cast<s32>(v);
	}

	// The short absolute forms (BSET/BCLR/BBC/BBS io8) reach this page of bank 0. Guess, see the board.
	constexpr u32 IO_SHORT_BASE = 0x000000;
} // namespace

struct SPC970::Operand
{
	u8 mode = M_NONE;
	u8 reg = 0;
	s32 disp = 0;
	u32 value = 0;
};

struct SPC970::Insn
{
	u8 op = OP_INVALID;
	u8 width = 2; // 1, 2 or 4
	u8 cc = 0;
	u8 bit = 0;
	u8 size = 0;
	u8 nops = 0;
	bool three = false; // table 6 forms o[2] = o[1] op o[0]
	Operand o[3];
	u32 target = 0;
};

struct SPC970::Loc
{
	u8 kind; // 0 register, 1 memory, 2 immediate, 3 control
	u8 reg;
	u32 addr; // memory address, or the immediate
};

namespace
{
	struct Reader
	{
		SPC970Bus& bus;
		u32 start;
		u32 pos;
		u8 u8_() { return bus.Fetch8((pos++) & 0xFFFFFF); }
		s8 s8_() { return static_cast<s8>(u8_()); }
		u16 u16_()
		{
			const u16 lo = u8_();
			return lo | (u8_() << 8);
		}
		s16 s16_() { return static_cast<s16>(u16_()); }
		u32 u24_()
		{
			const u32 lo = u16_();
			return lo | (u8_() << 16);
		}
		u32 next() const { return pos & 0xFFFFFF; }
	};

	constexpr u8 ALU[8] = {OP_XOR, OP_OR, OP_AND, OP_SUBX, OP_ADDX, OP_SUB, OP_ADD, OP_CMP};
	constexpr u8 BITOP[8] = {OP_BXOR, OP_BOR, OP_BAND, OP_BNOT, OP_BSET, OP_BCLR, OP_BLD, OP_BST};
	constexpr u8 SHIFT[8] = {OP_SHAL, OP_SHAR, OP_SHLL, OP_SHLR, OP_ROTL, OP_ROTR, OP_SHXL, OP_SHXR};
} // namespace

#define OPND(mode_, reg_, disp_, value_) \
	Operand \
	{ \
		static_cast<u8>(mode_), static_cast<u8>(reg_), static_cast<s32>(disp_), static_cast<u32>(value_) \
	}

bool SPC970::Decode(SPC970Bus& bus, u32 addr, Insn& in)
{
	Reader r{bus, addr, addr};
	in = Insn();
	Operand a, b;
	int pw = 1; // width given by the prefix

	auto done = [&](u8 op, int width) {
		in.op = op;
		in.width = static_cast<u8>(width);
		in.size = static_cast<u8>(r.pos - addr);
		return true;
	};
	auto bad = [&]() {
		in.op = OP_INVALID;
		in.size = static_cast<u8>(r.pos - addr);
		return false;
	};
	auto rel8 = [&]() {
		const s8 d = r.s8_();
		in.target = (r.next() + d) & 0xFFFFFF;
	};
	auto set = [&](std::initializer_list<Operand> ops) {
		in.nops = 0;
		for (const Operand& o : ops)
			in.o[in.nops++] = o;
	};
	// Second operand of table 6, from table 2 or 3's byte `op` (bits 4-7 = 8..C or E0/E1).
	auto second = [&](u8 op) -> Operand {
		const int lo = op & 7;
		switch (op >> 4)
		{
			case 0x8: return OPND(M_ABS, 0, 0, (lo << 8) | r.u8_());
			case 0x9: return OPND(M_DISP, lo, r.s16_(), 0);
			case 0xA: return OPND(M_DISP, lo, r.s8_(), 0);
			case 0xB: return OPND(M_IND, lo, 0, 0);
			case 0xC: return OPND(M_REG, lo, 0, 0);
			default: break;
		}
		if (op == 0xE0)
			return OPND(M_ABS16, 0, 0, r.u16_());
		return OPND(M_ABS, 0, 0, r.u24_()); // E1
	};
	// Table 6: both operands are known.
	auto table6 = [&](int width) {
		const u8 op = r.u8_();
		const int hi = op >> 4, lo = op & 7;
		if (hi <= 6 && !(op & 8))
		{
			set({a, b, OPND(M_REG, lo, 0, 0)});
			in.three = true;
			return done(ALU[hi], width);
		}
		set({a, b});
		if (op == 0xE7)
			return done(OP_MOV, width);
		if (op == 0xEE)
			return done(OP_DADDX, width);
		if (op == 0xEF)
			return done(OP_DSUBX, width);
		if (op >= 0xF8)
			return done(ALU[op - 0xF8], width);
		return bad();
	};

	// Table 2: general operand `a`.
	auto table2 = [&]() {
		const u8 op = r.u8_();
		const int hi = op >> 4, lo = op & 7;
		const bool h3 = (op & 8) != 0;
		if (hi <= 7)
		{
			if (!h3)
			{
				set({a, OPND(M_REG, lo, 0, 0)});
				return done(ALU[hi], pw);
			}
			set({a});
			in.bit = static_cast<u8>(lo);
			return done(BITOP[hi], pw);
		}
		if (hi >= 0x8 && hi <= 0xC)
		{
			if (!h3)
			{
				b = second(op);
				return table6(pw);
			}
			Operand d;
			switch (hi)
			{
				case 0x8: d = OPND(M_ABS, 0, 0, (lo << 8) | r.u8_()); break;
				case 0x9: d = OPND(M_DISP, lo, r.s16_(), 0); break;
				case 0xA: d = OPND(M_DISP, lo, r.s8_(), 0); break;
				case 0xB: d = OPND(M_IND, lo, 0, 0); break;
				default: d = OPND(M_REG, lo, 0, 0); break;
			}
			set({a, d});
			return done(OP_MOV, pw);
		}
		if (hi == 0xD)
		{
			set({a});
			in.bit = static_cast<u8>(lo);
			rel8();
			return done(h3 ? OP_BBS : OP_BBC, pw);
		}
		switch (op)
		{
			case 0xE0:
			case 0xE1:
				b = second(op);
				return table6(pw);
			case 0xE2:
			{
				// Table 7.
				const u8 op7 = r.u8_();
				const int hi7 = op7 >> 4, lo7 = op7 & 7;
				const bool h37 = (op7 & 8) != 0;
				if (hi7 <= 7)
				{
					if (!h37)
					{
						set({a, OPND(M_REG, lo7, 0, 0)});
						return done(ALU[hi7], 4);
					}
					// Bits 8-15, the number in RBn (ghidra-spc970 says bits 8-15 without a register, but 3.08J loads
					// RB0 right before its only three uses, at FD4720, FD475D and FD4798, which pass bit 7 of a byte).
					set({a});
					in.bit = static_cast<u8>(BIT_IN_REG | lo7);
					return done(BITOP[hi7], 2);
				}
				switch (hi7)
				{
					case 0x8:
						if (!h37)
						{
							set({a, OPND(M_REG, lo7, 0, 0)});
							return done(OP_MOV, 4);
						}
						set({OPND(M_REG, lo7, 0, 0), a});
						return done(OP_MOV, 4);
					case 0x9:
						if (!h37)
						{
							b = OPND(M_PREDEC, lo7, 0, 0);
							return table6(pw);
						}
						set({a, OPND(M_REG, lo7, 0, 0)});
						return done(OP_XCH, pw);
					case 0xA:
						b = OPND(M_POSTINC, lo7, 0, 0);
						return table6(pw);
					case 0xC:
						if (h37)
							return bad();
						set({a, OPND(M_REG, lo7, 0, 0)});
						return done(OP_MOVA, pw);
					case 0xD:
						set({a, OPND(M_REG, lo7, 0, 0)});
						in.bit = 4; // destination: long
						return done(h37 ? OP_MOVXU : OP_MOVX, pw);
					case 0xE:
						set({a, OPND(M_REG, lo7, 0, 0)});
						in.bit = 2; // destination: word
						return done(h37 ? OP_MOVXU : OP_MOVX, pw);
					default: return bad();
				}
			}
			case 0xE4: set({a}); return done(OP_NOT, pw);
			case 0xE5: set({a}); return done(OP_SWAP, pw);
			case 0xE6: set({a}); return done(OP_NEG, pw);
			case 0xE7: set({a}); return done(OP_PUSHA, pw);
			case 0xE8: set({a, OPND(M_ABS16, 0, 0, r.u16_())}); return done(OP_MOV, pw);
			case 0xE9: set({a, OPND(M_ABS, 0, 0, r.u24_())}); return done(OP_MOV, pw);
			case 0xEC: set({a}); return done(OP_INC, pw);
			case 0xED: set({a}); return done(OP_DEC, pw);
			case 0xEF: set({a}); return done(OP_PUSH, pw);
			default: break;
		}
		if (op >= 0xF0 && op <= 0xF7)
		{
			set({a});
			return done(SHIFT[op - 0xF0], pw);
		}
		return bad();
	};

	// Table 8: long immediate in a.value.
	auto table8 = [&]() {
		const u8 op = r.u8_();
		const int hi = op >> 4, lo = op & 7;
		const bool h3 = (op & 8) != 0;
		if (hi <= 7 && !h3)
		{
			set({a, OPND(M_REG, lo, 0, 0)});
			return done(ALU[hi], 4);
		}
		if (hi == 0x8 && !h3)
		{
			set({a, OPND(M_REG, lo, 0, 0)});
			return done(OP_MOV, 4);
		}
		// With a second operand the width stays the one of the prefix: the boot code clears RAM with
		// "MOV #0, @(RW0+)" and a count of words (ghidra-spc970 makes these long).
		if (hi == 0x9 && !h3)
		{
			b = OPND(M_PREDEC, lo, 0, 0);
			return table6(pw);
		}
		if (hi == 0xA)
		{
			b = OPND(M_POSTINC, lo, 0, 0);
			return table6(pw);
		}
		return bad();
	};

	// Table 3: immediate `a`.
	auto table3 = [&]() {
		const u8 op = r.u8_();
		const int hi = op >> 4, lo = op & 7;
		const bool h3 = (op & 8) != 0;
		if (hi <= 7)
		{
			if (!h3)
				set({a, OPND(M_REG, lo, 0, 0)});
			else
				set({a, OPND(M_ABS, 0, 0, (lo << 8) | r.u8_())});
			return done(ALU[hi], pw);
		}
		if (hi >= 0x8 && hi <= 0xC)
		{
			if (!h3)
			{
				b = second(op);
				return table6(pw);
			}
			Operand d;
			switch (hi)
			{
				case 0x8: d = OPND(M_ABS, 0, 0, (lo << 8) | r.u8_()); break;
				case 0x9: d = OPND(M_DISP, lo, r.s16_(), 0); break;
				case 0xA: d = OPND(M_DISP, lo, r.s8_(), 0); break;
				case 0xB: d = OPND(M_IND, lo, 0, 0); break;
				default: d = OPND(M_REG, lo, 0, 0); break;
			}
			set({a, d});
			return done(OP_MOV, pw);
		}
		if (hi == 0xD)
		{
			const int n = op & 15;
			set({a, OPND(M_DISP, 6, (n & 8) ? n - 16 : n, 0)});
			return done(OP_MOV, pw);
		}
		switch (op)
		{
			case 0xE0:
			case 0xE1:
				b = second(op);
				return table6(pw);
			case 0xE2: return table8();
			case 0xE7:
				a.value |= static_cast<u32>(r.u16_()) << 16;
				return table8();
			case 0xE4: set({a, OPND(M_CTRL, CTRL_CCR, 0, 0)}); return done(OP_ANDC, pw);
			case 0xE5: set({a, OPND(M_CTRL, CTRL_PSW, 0, 0)}); return done(OP_ANDC, pw);
			case 0xEC: set({a, OPND(M_CTRL, CTRL_CCR, 0, 0)}); return done(OP_ORC, pw);
			case 0xED: set({a, OPND(M_CTRL, CTRL_PSW, 0, 0)}); return done(OP_ORC, pw);
			case 0xE8: set({a, OPND(M_ABS16, 0, 0, r.u16_())}); return done(OP_MOV, pw);
			case 0xE9: set({a, OPND(M_ABS, 0, 0, r.u24_())}); return done(OP_MOV, pw);
			case 0xEF: set({a}); return done(OP_PUSH, pw);
			default: break;
		}
		if (hi == 0xF && !h3)
		{
			set({a, OPND(M_CTRL, lo, 0, 0)});
			return done(OP_MOVC, pw);
		}
		return bad();
	};

	// Table 4: register `a`.
	auto table4 = [&]() {
		const u8 op = r.u8_();
		const int hi = op >> 4, lo = op & 7;
		const bool h3 = (op & 8) != 0;
		if (hi <= 7)
		{
			// The prefix register is shifted by the count in the second one (mechadec; ghidra-spc970 differs).
			set({a, OPND(M_REG, lo, 0, 0)});
			return done(SHIFT[hi], h3 ? 2 : 1);
		}
		switch (hi)
		{
			case 0xA: set({a, OPND(M_REG, lo, 0, 0)}); return done(h3 ? OP_DIVU : OP_MULU, 2);
			case 0xB: set({a, OPND(M_REG, lo, 0, 0)}); return done(h3 ? OP_DIV : OP_MUL, 2);
			case 0xC: set({a, OPND(M_REG, lo, 0, 0)}); return done(h3 ? OP_DIVU : OP_MULU, 1);
			case 0xD: set({a, OPND(M_REG, lo, 0, 0)}); return done(h3 ? OP_DIV : OP_MUL, 1);
			case 0xF:
				if (!h3)
				{
					set({a, OPND(M_CTRL, lo, 0, 0)});
					return done(OP_MOVC, 2);
				}
				set({OPND(M_CTRL, lo, 0, 0), a});
				return done(OP_MOVCFROM, 2);
			default: break;
		}
		if (op >= 0xE0 && op <= 0xE7)
		{
			set({a});
			return done(SHIFT[op - 0xE0], 4);
		}
		switch (op)
		{
			case 0xE8: set({a}); return done(OP_MOVTOUSP, 2);
			case 0xE9: set({a}); return done(OP_MOVFROMUSP, 2);
			case 0xEC: set({OPND(M_IMM, 0, 0, lo), OPND(M_CTRL, a.reg, 0, 0)}); return done(OP_XORC, 1);
			case 0xED: set({a}); return done(OP_LDCTX, 1);
			case 0xEE: set({a}); return done(OP_NEG, 4);
			default: return bad();
		}
	};

	const u8 op = r.u8_();
	const int hi = op >> 4, lo = op & 7;
	const bool h3 = (op & 8) != 0;
	switch (hi)
	{
		case 0x0:
			in.cc = op & 15;
			rel8();
			return done(OP_BCC, 1);
		case 0x1:
			if (!h3)
			{
				a = OPND(M_REG, lo, 0, 0);
				return table4();
			}
			set({OPND(M_IMM, 0, 0, lo)});
			return done(OP_TJSR, 1);
		case 0x2:
		case 0x3:
		{
			const int n = op & 15;
			a = OPND(M_DISP, 6, (n & 8) ? n - 16 : n, 0);
			pw = hi == 0x2 ? 1 : 2;
			return table2();
		}
		case 0x4:
			set({OPND(M_IO, 0, 0, r.u8_())});
			in.bit = static_cast<u8>(lo);
			return done(h3 ? OP_BCLR : OP_BSET, 1);
		case 0x5:
			set({OPND(M_IO, 0, 0, r.u8_())});
			in.bit = static_cast<u8>(lo);
			rel8();
			return done(h3 ? OP_BBS : OP_BBC, 1);
		case 0x6:
		case 0x7:
		{
			const u8 o = hi == 0x6 ? OP_MOV : OP_CMP;
			if (!h3)
			{
				set({OPND(M_IMM, 0, 0, r.u8_()), OPND(M_REG, lo, 0, 0)});
				return done(o, 1);
			}
			set({OPND(M_IMM, 0, 0, r.u16_()), OPND(M_REG, lo, 0, 0)});
			return done(o, 2);
		}
		case 0x8:
			pw = h3 ? 2 : 1;
			a = OPND(M_ABS, 0, 0, (lo << 8) | r.u8_());
			return table2();
		case 0x9:
			pw = h3 ? 2 : 1;
			a = OPND(M_DISP, lo, r.s16_(), 0);
			return table2();
		case 0xA:
			pw = h3 ? 2 : 1;
			a = OPND(M_DISP, lo, r.s8_(), 0);
			return table2();
		case 0xB:
			pw = h3 ? 2 : 1;
			a = OPND(M_IND, lo, 0, 0);
			return table2();
		case 0xC:
			pw = h3 ? 2 : 1;
			a = OPND(M_REG, lo, 0, 0);
			return table2();
		case 0xD:
			pw = h3 ? 2 : 1;
			a = OPND(M_IMM, 0, 0, lo);
			return table3();
		default: break;
	}

	switch (op)
	{
		case 0xE0: pw = 1; a = OPND(M_ABS16, 0, 0, r.u16_()); return table2();
		case 0xE1: pw = 1; a = OPND(M_ABS, 0, 0, r.u24_()); return table2();
		case 0xE2: pw = 1; a = OPND(M_IMM, 0, 0, r.u8_()); return table3();
		case 0xE4:
		{
			const u16 t = r.u16_();
			in.target = (r.next() & 0xFF0000) | t;
			return done(OP_JSR, 2);
		}
		case 0xE5:
		{
			const u16 t = r.u16_();
			in.target = (r.next() & 0xFF0000) | t;
			return done(OP_JMP, 2);
		}
		case 0xE6: set({OPND(M_IMM, 0, 0, r.u8_())}); return done(OP_LINK, 2);
		case 0xE7: pw = 1; a = OPND(M_POP, 7, 0, 0); return table2();
		case 0xE8: pw = 2; a = OPND(M_ABS16, 0, 0, r.u16_()); return table2();
		case 0xE9: pw = 2; a = OPND(M_ABS, 0, 0, r.u24_()); return table2();
		case 0xEA: pw = 2; a = OPND(M_IMM, 0, 0, r.u16_()); return table3();
		case 0xEC: in.target = r.u24_(); return done(OP_PJSR, 2);
		case 0xED: in.target = r.u24_(); return done(OP_PJMP, 2);
		case 0xEE: set({OPND(M_IMM, 0, 0, r.u16_())}); return done(OP_LINK, 2);
		case 0xEF: pw = 2; a = OPND(M_POP, 7, 0, 0); return table2();
		case 0xF1: return done(OP_TRAPE, 2);
		case 0xF2:
		{
			const u8 v = r.u8_();
			set({OPND(M_IMM, 0, 0, v)});
			if (v == 0xC8) // takes an inline byte (ghidra-spc970)
				in.o[in.nops++] = OPND(M_IMM, 0, 0, r.u8_());
			return done(OP_TRAPA, 2);
		}
		case 0xF3:
		{
			// Table 5.
			const u8 op5 = r.u8_();
			const int hi5 = op5 >> 4, lo5 = op5 & 7;
			const bool h35 = (op5 & 8) != 0;
			switch (hi5)
			{
				case 0x0:
				{
					in.cc = op5 & 15;
					const s16 d = r.s16_();
					in.target = (r.next() + d) & 0xFFFFFF;
					return done(OP_BCC, 2);
				}
				case 0x3:
					set({OPND(M_REG, lo5, 0, 0)});
					rel8();
					return done(OP_DBNZ, h35 ? 2 : 1);
				case 0x9:
					pw = h35 ? 2 : 1;
					a = OPND(M_PREDEC, lo5, 0, 0);
					return table2();
				case 0xA:
					pw = h35 ? 2 : 1;
					a = OPND(M_POSTINC, lo5, 0, 0);
					return table2();
				case 0xC:
					set({OPND(M_REG, lo5, 0, 0)});
					return done(h35 ? OP_JSR : OP_JMP, 2);
				case 0xD:
					set({OPND(M_CTRL, lo5, 0, 0)});
					return done(h35 ? OP_PUSHC : OP_POPC, 2);
				default: break;
			}
			if (op5 == 0xE2)
				return done(OP_SLEEP, 2);
			if (op5 == 0xE3)
				return done(OP_STOP, 2);
			return bad();
		}
		case 0xF5: return done(OP_REIT, 2);
		case 0xF6: return done(OP_UNLK, 2);
		case 0xF7:
		{
			// LDM: bit 7 is RW0, bit 0 SP.
			const u8 m = r.u8_();
			u32 list = 0;
			for (int i = 0; i < 8; i++)
				if (m & (0x80 >> i))
					list |= 1u << i;
			set({OPND(M_LIST, 0, 0, list)});
			return done(OP_LDM, 2);
		}
		case 0xF8: set({OPND(M_LIST, 0, 0, r.u8_())}); return done(OP_STM, 2); // bit 0 is RW0
		case 0xFA: return done(OP_RTS, 2);
		case 0xFB: return done(OP_PRTS, 2);
		case 0xFC: return done(OP_EI, 2);
		case 0xFD: return done(OP_DI, 2);
		case 0xFE: pw = 2; a = OPND(M_IMM, 0, 0, r.u8_()); return table3();
		case 0xFF: return done(OP_NOP, 2);
		default: return bad();
	}
}

#undef OPND

// ---------------------------------------------------------------------------------------------------------------
// Disassembler
// ---------------------------------------------------------------------------------------------------------------

namespace
{
	std::string RegName(int n, int width)
	{
		static const char* w[8] = {"RW0", "RW1", "RW2", "RW3", "RW4", "RW5", "FP", "SP"};
		char buf[8];
		if (width == 1)
			std::snprintf(buf, sizeof(buf), "RB%d", n);
		else if (width == 4)
			std::snprintf(buf, sizeof(buf), "RL%d", n);
		else
			return w[n & 7];
		return buf;
	}
} // namespace

void SPC970::Analyze(SPC970Bus& bus, u32 addr, InsnInfo& info)
{
	Insn in;
	info = InsnInfo();
	info.valid = Decode(bus, addr, in);
	info.size = in.size ? in.size : 1;
	info.target = in.target;
	info.width = in.width;
	info.name = OP_NAMES[in.op];
	switch (in.op)
	{
		case OP_BCC: info.flow = in.cc == 0 ? FLOW_JUMP : in.cc == 1 ? FLOW_NORMAL : FLOW_BRANCH; break;
		case OP_BBC:
		case OP_BBS:
		case OP_DBNZ: info.flow = FLOW_BRANCH; break;
		case OP_JMP:
		case OP_PJMP: info.flow = in.nops ? FLOW_INDIRECT : FLOW_JUMP; break;
		case OP_JSR:
		case OP_PJSR: info.flow = in.nops ? FLOW_INDIRECT_CALL : FLOW_CALL; break;
		case OP_RTS:
		case OP_PRTS:
		case OP_REIT:
		case OP_SLEEP:
		case OP_STOP:
		case OP_TRAPE: info.flow = FLOW_END; break;
		case OP_INVALID: info.flow = FLOW_END; break;
		default: info.flow = FLOW_NORMAL; break;
	}
	for (int i = 0; i < in.nops; i++)
	{
		const Operand& o = in.o[i];
		if (o.mode == M_ABS || o.mode == M_ABS16 || o.mode == M_IO)
		{
			info.abs[info.nabs] = o.mode == M_IO ? (IO_SHORT_BASE | o.value) : o.value;
			info.abs_dp[info.nabs] = o.mode == M_ABS16;
			info.nabs++;
		}
	}
}

u32 SPC970::Disassemble(SPC970Bus& bus, u32 addr, std::string* text)
{
	Insn in;
	Decode(bus, addr, in);
	const u32 size = in.size ? in.size : 1;
	if (!text)
		return size;

	char buf[64];
	std::string s;
	for (u32 i = 0; i < 9; i++)
	{
		if (i < size)
			std::snprintf(buf, sizeof(buf), "%02x", bus.Fetch8((addr + i) & 0xFFFFFF));
		else
			std::snprintf(buf, sizeof(buf), "  ");
		s += buf;
	}
	s += ' ';
	if (in.op == OP_INVALID)
	{
		*text = s + "???";
		return size;
	}

	std::string m = OP_NAMES[in.op];
	if (in.op == OP_BCC)
		m += CC_NAMES[in.cc];
	const bool sized = !(in.op == OP_BCC || in.op == OP_JSR || in.op == OP_JMP || in.op == OP_PJSR || in.op == OP_PJMP ||
						 in.op == OP_RTS || in.op == OP_PRTS || in.op == OP_REIT || in.op == OP_TJSR || in.op == OP_TRAPA ||
						 in.op == OP_TRAPE || in.op == OP_LINK || in.op == OP_UNLK || in.op == OP_LDM || in.op == OP_STM ||
						 in.op == OP_EI || in.op == OP_DI || in.op == OP_NOP || in.op == OP_POPC || in.op == OP_PUSHC ||
						 in.op == OP_SLEEP || in.op == OP_STOP || in.op == OP_LDCTX || in.op == OP_XORC);
	if (sized)
		m += in.width == 1 ? ".B" : in.width == 2 ? ".W" : ".L";
	s += m;
	s.resize(std::max<size_t>(s.size(), 19 + 8 + 1), ' ');

	auto fmt = [&](const Operand& o, int width) -> std::string {
		switch (o.mode)
		{
			case M_REG: return RegName(o.reg, width);
			case M_CTRL: return CTRL_NAMES[o.reg & 7];
			case M_IMM: std::snprintf(buf, sizeof(buf), "#0x%X", o.value); return buf;
			case M_ABS: std::snprintf(buf, sizeof(buf), "[0x%06X]", o.value); return buf;
			case M_ABS16: std::snprintf(buf, sizeof(buf), "[DP:0x%04X]", o.value); return buf;
			case M_IO: std::snprintf(buf, sizeof(buf), "io[0x%02X]", o.value); return buf;
			case M_DISP: std::snprintf(buf, sizeof(buf), "@(%d,%s)", o.disp, RegName(o.reg, 2).c_str()); return buf;
			case M_IND: return "@(" + RegName(o.reg, 2) + ")";
			case M_PREDEC: return "@(-" + RegName(o.reg, 2) + ")";
			case M_POSTINC: return "@(" + RegName(o.reg, 2) + "+)";
			case M_POP: return "@(SP+)";
			case M_LIST:
			{
				std::string l = "{";
				for (int i = 0; i < 8; i++)
					if (o.value & (1u << i))
						l += (l.size() > 1 ? "," : "") + RegName(i, 2);
				return l + "}";
			}
			default: return "?";
		}
	};

	std::string ops;
	for (int i = 0; i < in.nops; i++)
	{
		int w = in.width;
		if ((in.op >= OP_MULU && in.op <= OP_DIV) && i == 1)
			w = in.width * 2;
		if ((in.op == OP_MOVX || in.op == OP_MOVXU) && i == 1)
			w = in.bit;
		if (in.op == OP_MOVA && i == 1)
			w = 2;
		if ((in.op == OP_SHAL || in.op == OP_SHAR || in.op == OP_SHLL || in.op == OP_SHLR || in.op == OP_ROTL ||
				in.op == OP_ROTR || in.op == OP_SHXL || in.op == OP_SHXR) &&
			i == 1)
			w = 2;
		std::string t = fmt(in.o[i], w);
		if (i == 0 && in.op >= OP_BXOR && in.op <= OP_BST)
			t += (in.bit & BIT_IN_REG) ? (".RB" + std::to_string(in.bit & 7)) : ("." + std::to_string(in.bit));
		if (i == 0 && (in.op == OP_BBC || in.op == OP_BBS))
			t += "." + std::to_string(in.bit);
		ops += (i ? ", " : "") + t;
	}
	if (in.op == OP_BCC || in.op == OP_BBC || in.op == OP_BBS || in.op == OP_DBNZ || in.op == OP_PJSR || in.op == OP_PJMP ||
		((in.op == OP_JSR || in.op == OP_JMP) && in.nops == 0))
	{
		std::snprintf(buf, sizeof(buf), "0x%06X", in.target);
		ops += (ops.empty() ? "" : ", ") + std::string(buf);
	}
	if ((in.op == OP_JSR || in.op == OP_JMP) && in.nops == 1)
		ops = "@(" + RegName(in.o[0].reg, 2) + ")";
	*text = s + ops;
	return size;
}

std::string SPC970::DumpRegisters() const
{
	char buf[256];
	std::snprintf(buf, sizeof(buf),
		"PC=%06X PSW=%04X RW0=%04X RW1=%04X RW2=%04X RW3=%04X RW4=%04X RW5=%04X FP=%04X SP=%04X(%s %04X) DP=%02X EP=%02X TP=%02X",
		m_pc, m_psw, m_r[0], m_r[1], m_r[2], m_r[3], m_r[4], m_r[5], m_r[6], m_r[7], (m_psw & PSW_S) ? "usp" : "ssp",
		m_other_sp, m_dp, m_ep, m_tp);
	return buf;
}

// ---------------------------------------------------------------------------------------------------------------
// Execution
// ---------------------------------------------------------------------------------------------------------------

SPC970::SPC970(SPC970Bus& bus)
	: m_bus(bus)
{
}

void SPC970::Log(const char* fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (log_func)
		log_func(buf);
#ifndef MECHA_STANDALONE
	else
		Console.WriteLn("SPC970: %s", buf);
#else
	else
		std::fprintf(stderr, "SPC970: %s\n", buf);
#endif
}

void SPC970::Reset()
{
	std::memset(m_banks, 0, sizeof(m_banks));
	std::memset(m_r, 0, sizeof(m_r));
	m_bank = 0;
	m_psw = 0xE000 | PSW_S; // interrupts masked, supervisor (guess)
	m_dp = m_ep = m_tp = m_utp = 0;
	m_other_sp = 0;
	m_irq_vector = 0;
	m_irq_level = 0;
	m_sleeping = false;
	m_crashed = false;
	m_idle = false;
	m_total_cycles = 0;
	m_unknown_logged = 0;
	const u32 v = m_bus.Read16(RESET_VECTOR) | (m_bus.Read8(RESET_VECTOR + 2) << 16);
	m_pc = v & 0xFFFFFF;
}

void SPC970::SetPSW(u16 psw)
{
	// RW0-FP and USP are banked by BCR, SSP is not: the kernel switches to the bank of the next task while it
	// uses the system stack, then reads that task's USP (FFCD86) which it never saved anywhere.
	const u32 bank = (psw >> 8) & 31;
	if (bank != m_bank)
	{
		u16& usp = UserSP();
		std::memcpy(m_banks[m_bank], m_r, sizeof(u16) * 7);
		m_banks[m_bank][7] = usp;
		std::memcpy(m_r, m_banks[bank], sizeof(u16) * 7);
		usp = m_banks[bank][7];
		m_bank = bank;
	}
	// SP is the system stack pointer when S is set, else the user one.
	if ((psw ^ m_psw) & PSW_S)
		std::swap(m_r[7], m_other_sp);
	m_psw = psw;
}

u8 SPC970::GetCtrl(int n) const
{
	switch (n & 7)
	{
		case CTRL_UTP: return m_utp;
		case CTRL_DP: return m_dp;
		case CTRL_EP: return m_ep;
		case CTRL_TP: return m_tp;
		case CTRL_CCR: return static_cast<u8>(m_psw);
		case CTRL_PSW: return static_cast<u8>(m_psw);
		case CTRL_IM: return static_cast<u8>(m_psw >> 13);
		default: return static_cast<u8>((m_psw >> 8) & 31);
	}
}

void SPC970::SetCtrl(int n, u16 value)
{
	switch (n & 7)
	{
		case CTRL_UTP: m_utp = static_cast<u8>(value); break;
		case CTRL_DP: m_dp = static_cast<u8>(value); break;
		case CTRL_EP: m_ep = static_cast<u8>(value); break;
		case CTRL_TP: m_tp = static_cast<u8>(value); break;
		case CTRL_CCR: SetPSW((m_psw & 0xFF00) | (value & 0xFF)); break;
		case CTRL_PSW: SetPSW(value); break;
		case CTRL_IM: SetPSW((m_psw & 0x1FFF) | ((value & 7) << 13)); break;
		default: SetPSW((m_psw & 0xE0FF) | ((value & 31) << 8)); break;
	}
}

u32 SPC970::ReadReg(int n, int width) const
{
	n &= 7;
	if (width == 1)
		return m_r[n] & 0xFF;
	if (width == 2)
		return m_r[n];
	// RLn is RWn (low half) and RWn+1 (high half), as in ghidra-spc970.
	return m_r[n] | (static_cast<u32>(m_r[(n + 1) & 7]) << 16);
}

void SPC970::WriteReg(int n, int width, u32 value)
{
	n &= 7;
	if (width == 1)
		m_r[n] = (m_r[n] & 0xFF00) | (value & 0xFF);
	else if (width == 2)
		m_r[n] = static_cast<u16>(value);
	else
	{
		m_r[n] = static_cast<u16>(value);
		m_r[(n + 1) & 7] = static_cast<u16>(value >> 16);
	}
}

u32 SPC970::Pointer(int n) const
{
	n &= 7;
	const u32 page = n < 4 ? m_dp : n < 6 ? m_ep : StackPage();
	return (page << 16) | m_r[n];
}

void SPC970::Push16(u16 value)
{
	m_r[7] -= 2;
	m_bus.Write16((StackPage() << 16) | m_r[7], value);
}

u16 SPC970::Pop16()
{
	const u16 v = m_bus.Read16((StackPage() << 16) | m_r[7]);
	m_r[7] += 2;
	return v;
}

SPC970::Loc SPC970::Resolve(const Operand& op, int width)
{
	switch (op.mode)
	{
		case M_REG: return {0, op.reg, 0};
		case M_CTRL: return {3, op.reg, 0};
		case M_IMM: return {2, 0, op.value};
		case M_ABS: return {1, 0, op.value & 0xFFFFFF};
		case M_ABS16: return {1, 0, (static_cast<u32>(m_dp) << 16) | (op.value & 0xFFFF)};
		case M_IO: return {1, 0, IO_SHORT_BASE | (op.value & 0xFF)};
		case M_DISP:
		{
			const u32 p = Pointer(op.reg);
			// RW0-RW5 wrap inside their page, FP/SP are 24 bits wide (ghidra-spc970).
			if (op.reg < 6)
				return {1, 0, (p & 0xFF0000) | ((p + op.disp) & 0xFFFF)};
			return {1, 0, (p + op.disp) & 0xFFFFFF};
		}
		case M_IND: return {1, 0, Pointer(op.reg)};
		case M_PREDEC:
		{
			const int step = (op.reg == 7 && width == 1) ? 2 : width;
			m_r[op.reg & 7] -= step;
			return {1, 0, Pointer(op.reg)};
		}
		case M_POSTINC:
		{
			const u32 p = Pointer(op.reg);
			const int step = (op.reg == 7 && width == 1) ? 2 : width;
			m_r[op.reg & 7] += step;
			return {1, 0, p};
		}
		case M_POP:
		{
			const u32 p = (StackPage() << 16) | m_r[7];
			m_r[7] += width == 4 ? 4 : 2;
			return {1, 0, p};
		}
		default: return {2, 0, 0};
	}
}

u32 SPC970::ReadLoc(const Loc& l, int width)
{
	switch (l.kind)
	{
		case 0: return ReadReg(l.reg, width);
		case 2: return l.addr & Mask(width);
		case 3: return l.reg == CTRL_PSW ? m_psw : GetCtrl(l.reg);
		default: break;
	}
	if (width == 1)
		return m_bus.Read8(l.addr);
	if (width == 2)
		return m_bus.Read16(l.addr);
	return m_bus.Read16(l.addr) | (static_cast<u32>(m_bus.Read16((l.addr + 2) & 0xFFFFFF)) << 16);
}

void SPC970::WriteLoc(const Loc& l, int width, u32 value)
{
	switch (l.kind)
	{
		case 0: WriteReg(l.reg, width, value); return;
		case 2: return;
		case 3: SetCtrl(l.reg, static_cast<u16>(value)); return;
		default: break;
	}
	if (width == 1)
		m_bus.Write8(l.addr, static_cast<u8>(value));
	else if (width == 2)
		m_bus.Write16(l.addr, static_cast<u16>(value));
	else
	{
		m_bus.Write16(l.addr, static_cast<u16>(value));
		m_bus.Write16((l.addr + 2) & 0xFFFFFF, static_cast<u16>(value >> 16));
	}
}

bool SPC970::Condition(int cc) const
{
	const bool z = Flag(PSW_Z), x = Flag(PSW_X), v = Flag(PSW_V), m = Flag(PSW_M);
	switch (cc & 15)
	{
		case 0x0: return true;
		case 0x1: return false;
		case 0x2: return x && !z;
		case 0x3: return !x || z;
		case 0x4: return !x;
		case 0x5: return x;
		case 0x6: return !z;
		case 0x7: return z;
		case 0x8: return !v;
		case 0x9: return v;
		case 0xA: return !m;
		case 0xB: return m;
		case 0xC: return m == v;
		case 0xD: return m != v;
		case 0xE: return !z && m == v;
		default: return z || m != v;
	}
}

void SPC970::SetNZ(u32 value, int width)
{
	value &= Mask(width);
	SetFlag(PSW_Z, value == 0);
	SetFlag(PSW_M, (value & SignBit(width)) != 0);
}

void SPC970::TakeInterrupt(u32 vector, u8 level)
{
	// Frame as REIT pops it: the PC on top, then CP, then the PSW, on the system stack (like PJSR). The kernel
	// builds this frame for a new task (FFCD8C) and tests S at SP+4 to find out whether it interrupted a task.
	const u16 old = m_psw;
	SetPSW(m_psw | PSW_S);
	Push16(old);
	Push16(static_cast<u16>(m_pc >> 16));
	Push16(static_cast<u16>(m_pc));
	SetPSW((m_psw & 0x1FFF) | ((level & 7) << 13));
	const u32 v = m_bus.Read16(vector) | (m_bus.Read8(vector + 2) << 16);
	m_pc = v & 0xFFFFFF;
	m_sleeping = false;
}

u32 SPC970::Step()
{
	if (m_irq_level && AcceptsInterrupt(m_irq_level))
	{
		const u32 v = m_irq_vector;
		const u8 l = m_irq_level;
		m_irq_level = 0; // the board raises it again while the source is pending
		TakeInterrupt(v, l);
		m_bus.InterruptTaken(v);
		m_idle = false;
		m_total_cycles += 12;
		return 12;
	}
	if (m_sleeping || m_crashed)
	{
		m_total_cycles += 4;
		return 4;
	}

	Insn in;
	const u32 pc = m_pc;
	m_history[m_history_pos] = pc;
	m_history_pos = (m_history_pos + 1) % HISTORY;
	if (!Decode(m_bus, pc, in))
	{
		std::string t;
		Disassemble(m_bus, pc, &t);
		Log("undefined instruction at %06X: %s", pc, t.c_str());
		m_crashed = true;
		return 4;
	}
	m_pc = (pc + in.size) & 0xFFFFFF;
	m_idle = false;
	Execute(in);
	const u32 cycles = 1 + in.size; // guess
	m_total_cycles += cycles;
	return cycles;
}

// Bit number of a bit operation. A word in memory numbers its bits from the byte at the higher address: bits 0-7
// are in byte A+1, 8-15 in byte A (BCLR.W [0x2B0].1 at FDA53E and BCLR.B [0x2B1].1 at FFC7F9 clear the same flag;
// BSET.W [0x19E0].0 at FD7E5B is another flag than the lock at BSET.B [0x19E0].0). Words are little endian, so
// in the value read the bit is n ^ 8. Word registers follow the same rule: the initial permutation of the software
// DES (3.06J FD1374) stores bits 0-7 to RB4 and RW4 in turn, so RW4.n is bit n of the high byte.
u32 SPC970::BitNumber(const Insn& in, int width) const
{
	u32 bit = in.bit;
	if (in.bit & BIT_IN_REG)
		bit = (m_r[in.bit & 7] & 7) | 8;
	if (width == 2)
		bit ^= 8;
	return bit & (width * 8 - 1);
}

void SPC970::Execute(const Insn& in)
{
	const int w = in.width;
	const u32 mask = Mask(w);
	const u32 sign = SignBit(w);

	auto alu = [&](u8 op, u32 d, u32 s) -> u32 {
		d &= mask;
		s &= mask;
		u32 r = 0;
		switch (op)
		{
			case OP_XOR: r = d ^ s; SetFlag(PSW_V, false); SetNZ(r, w); return r;
			case OP_OR: r = d | s; SetFlag(PSW_V, false); SetNZ(r, w); return r;
			case OP_AND: r = d & s; SetFlag(PSW_V, false); SetNZ(r, w); return r;
			case OP_ADD:
			case OP_ADDX:
			{
				const u32 c = (op == OP_ADDX && Flag(PSW_X)) ? 1 : 0;
				const u64 full = static_cast<u64>(d) + s + c;
				r = static_cast<u32>(full) & mask;
				SetFlag(PSW_X, (full >> (w * 8)) != 0);
				SetFlag(PSW_V, (~(d ^ s) & (d ^ r) & sign) != 0);
				SetFlag(PSW_M, (r & sign) != 0);
				// ADDX/SUBX keep Z when the result is zero, for multi-word arithmetic (guess, ghidra-spc970 only
				// does this for SUBX).
				if (op == OP_ADD || r != 0)
					SetFlag(PSW_Z, r == 0);
				return r;
			}
			case OP_SUB:
			case OP_SUBX:
			case OP_CMP:
			{
				const u32 c = (op == OP_SUBX && !Flag(PSW_X)) ? 1 : 0;
				const u64 full = static_cast<u64>(d) - s - c;
				r = static_cast<u32>(full) & mask;
				SetFlag(PSW_X, static_cast<u64>(d) >= static_cast<u64>(s) + c); // no borrow
				SetFlag(PSW_V, ((d ^ s) & (d ^ r) & sign) != 0);
				SetFlag(PSW_M, (r & sign) != 0);
				if (op != OP_SUBX || r != 0)
					SetFlag(PSW_Z, r == 0);
				return r;
			}
			default: return d;
		}
	};

	auto shift = [&](u8 op, u32 v, int width) -> u32 {
		const u32 m = Mask(width), sb = SignBit(width);
		v &= m;
		u32 r = v;
		switch (op)
		{
			case OP_SHAL:
				r = (v << 1) & m;
				SetFlag(PSW_X, (v & sb) != 0);
				SetNZ(r, width);
				SetFlag(PSW_V, ((v ^ r) & sb) != 0);
				return r;
			case OP_SHAR: r = ((v >> 1) | (v & sb)) & m; SetFlag(PSW_X, v & 1); break;
			case OP_SHLL: r = (v << 1) & m; SetFlag(PSW_X, (v & sb) != 0); break;
			case OP_SHLR: r = v >> 1; SetFlag(PSW_X, v & 1); break;
			case OP_ROTL: r = ((v << 1) | ((v & sb) ? 1 : 0)) & m; SetFlag(PSW_X, (v & sb) != 0); break;
			case OP_ROTR: r = (v >> 1) | ((v & 1) ? sb : 0); SetFlag(PSW_X, v & 1); break;
			case OP_SHXL: r = ((v << 1) | (Flag(PSW_X) ? 1 : 0)) & m; SetFlag(PSW_X, (v & sb) != 0); break;
			case OP_SHXR: r = (v >> 1) | (Flag(PSW_X) ? sb : 0); SetFlag(PSW_X, v & 1); break;
			default: break;
		}
		SetNZ(r, width);
		SetFlag(PSW_V, false);
		return r;
	};

	switch (in.op)
	{
		case OP_XOR:
		case OP_OR:
		case OP_AND:
		case OP_SUBX:
		case OP_ADDX:
		case OP_SUB:
		case OP_ADD:
		case OP_CMP:
		{
			if (in.three)
			{
				// Table 6: reg = o1 op o0, like the two operand forms (the kernel computes a stack top with
				// SUB.W #0x10, @(table), RW3).
				const Loc la = Resolve(in.o[0], w), lb = Resolve(in.o[1], w);
				const u32 va = ReadLoc(la, w), vb = ReadLoc(lb, w);
				const u32 r = alu(in.op, vb, va);
				WriteReg(in.o[2].reg, w, r);
				break;
			}
			const Loc ls = Resolve(in.o[0], w), ld = Resolve(in.o[1], w);
			const u32 s = ReadLoc(ls, w);
			// ADD.B #imm, SP adds to the whole SP (ghidra-spc970).
			if (in.op == OP_ADD && w == 1 && ld.kind == 0 && ld.reg == 7 && ls.kind == 2)
			{
				m_r[7] = static_cast<u16>(m_r[7] + s);
				break;
			}
			const u32 d = ReadLoc(ld, w);
			const u32 r = alu(in.op, d, s);
			if (in.op != OP_CMP)
				WriteLoc(ld, w, r);
			break;
		}

		case OP_BXOR:
		case OP_BOR:
		case OP_BAND:
		case OP_BNOT:
		case OP_BSET:
		case OP_BCLR:
		case OP_BLD:
		case OP_BST:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 v = ReadLoc(l, w);
			const u32 b = 1u << BitNumber(in, w);
			const bool set = (v & b) != 0;
			switch (in.op)
			{
				case OP_BXOR: SetFlag(PSW_X, Flag(PSW_X) != set); break;
				case OP_BOR: SetFlag(PSW_X, Flag(PSW_X) || set); break;
				case OP_BAND: SetFlag(PSW_X, Flag(PSW_X) && set); break;
				case OP_BLD: SetFlag(PSW_X, set); break;
				case OP_BNOT: WriteLoc(l, w, v ^ b); break;
				case OP_BSET: WriteLoc(l, w, v | b); break;
				case OP_BCLR: WriteLoc(l, w, v & ~b); break;
				case OP_BST: WriteLoc(l, w, Flag(PSW_X) ? (v | b) : (v & ~b)); break;
				default: break;
			}
			break;
		}

		case OP_BBC:
		case OP_BBS:
		{
			const Loc l = Resolve(in.o[0], w);
			const bool set = (ReadLoc(l, w) >> BitNumber(in, w)) & 1;
			if (set == (in.op == OP_BBS))
			{
				if (in.target == ((m_pc - in.size) & 0xFFFFFF))
					m_idle = true;
				m_pc = in.target;
			}
			break;
		}

		case OP_SHAL:
		case OP_SHAR:
		case OP_SHLL:
		case OP_SHLR:
		case OP_ROTL:
		case OP_ROTR:
		case OP_SHXL:
		case OP_SHXR:
		{
			const Loc l = Resolve(in.o[0], w);
			u32 v = ReadLoc(l, w);
			if (in.nops == 2)
			{
				// Table 4: shift by the count in a register.
				const u32 count = ReadReg(in.o[1].reg, 2) & 63;
				for (u32 i = 0; i < count; i++)
					v = shift(in.op, v, w);
				if (count == 0)
					SetNZ(v, w);
			}
			else
				v = shift(in.op, v, w);
			WriteLoc(l, w, v);
			break;
		}

		case OP_MOV:
		{
			const Loc ls = Resolve(in.o[0], w);
			const u32 v = ReadLoc(ls, w);
			const Loc ld = Resolve(in.o[1], w);
			WriteLoc(ld, w, v);
			SetNZ(v, w);
			SetFlag(PSW_V, false);
			break;
		}

		case OP_BCC:
			if (Condition(in.cc))
			{
				if (in.target == ((m_pc - in.size) & 0xFFFFFF))
					m_idle = true;
				m_pc = in.target;
			}
			break;

		case OP_DBNZ:
		{
			const u32 v = (ReadReg(in.o[0].reg, w) - 1) & mask;
			WriteReg(in.o[0].reg, w, v);
			if (v != 0)
				m_pc = in.target;
			break;
		}

		case OP_JSR:
		case OP_JMP:
		{
			u32 target = in.target;
			if (in.nops == 1)
			{
				// @Rn: the code page stays (guess; ghidra-spc970 uses the data page of the register).
				target = (m_pc & 0xFF0000) | m_r[in.o[0].reg & 7];
			}
			if (in.op == OP_JSR)
				Push16(static_cast<u16>(m_pc));
			m_pc = target;
			break;
		}

		case OP_PJSR:
			Push16(static_cast<u16>(m_pc >> 16));
			Push16(static_cast<u16>(m_pc));
			m_pc = in.target;
			break;

		case OP_PJMP: m_pc = in.target; break;

		case OP_RTS:
		{
			const u16 pc = Pop16();
			m_pc = (m_pc & 0xFF0000) | pc;
			break;
		}

		case OP_PRTS:
		{
			const u16 pc = Pop16();
			const u16 cp = Pop16();
			m_pc = ((cp & 0xFF) << 16) | pc;
			break;
		}

		case OP_REIT:
		{
			const u16 pc = Pop16();
			const u16 cp = Pop16();
			const u16 psw = Pop16();
			m_pc = ((cp & 0xFF) << 16) | pc;
			SetCtrl(CTRL_PSW, psw);
			break;
		}

		case OP_LINK:
			Push16(m_r[6]);
			m_r[6] = m_r[7];
			m_r[7] = static_cast<u16>(m_r[7] - in.o[0].value);
			break;

		case OP_UNLK:
			m_r[7] = m_r[6];
			m_r[6] = Pop16();
			break;

		case OP_STM:
			// Lowest register first: the firmware makes far calls with "XCH RW0,RW1; STM {RW0,RW1}; PRTS",
			// which needs RW1 (the offset) on top.
			for (int i = 0; i < 8; i++)
				if (in.o[0].value & (1u << i))
					Push16(m_r[i]);
			break;

		case OP_LDM:
			for (int i = 7; i >= 0; i--)
				if (in.o[0].value & (1u << i))
					m_r[i] = Pop16();
			break;

		case OP_EI: m_psw |= PSW_I; break;
		case OP_DI: m_psw &= ~PSW_I; break;
		case OP_NOP: break;

		case OP_NOT:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 r = ~ReadLoc(l, w) & mask;
			WriteLoc(l, w, r);
			SetNZ(r, w);
			SetFlag(PSW_V, false);
			break;
		}

		case OP_SWAP:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 v = ReadLoc(l, w);
			WriteLoc(l, w, w == 1 ? (((v << 4) | (v >> 4)) & 0xFF) : (((v << 8) | (v >> 8)) & 0xFFFF));
			break;
		}

		case OP_NEG:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 v = ReadLoc(l, w);
			const u32 r = (0 - v) & mask;
			WriteLoc(l, w, r);
			SetFlag(PSW_X, v == 0);
			SetFlag(PSW_V, v == sign);
			SetNZ(r, w);
			break;
		}

		case OP_PUSHA:
		{
			const Loc l = Resolve(in.o[0], w);
			Push16(static_cast<u16>(l.kind == 1 ? l.addr : ReadLoc(l, w)));
			break;
		}

		case OP_PUSH:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 v = ReadLoc(l, w);
			if (w == 4)
			{
				Push16(static_cast<u16>(v >> 16));
				Push16(static_cast<u16>(v));
			}
			else
				Push16(static_cast<u16>(v));
			break;
		}

		case OP_INC:
		case OP_DEC:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 v = ReadLoc(l, w);
			WriteLoc(l, w, alu(in.op == OP_INC ? OP_ADD : OP_SUB, v, 1));
			break;
		}

		case OP_MULU:
		case OP_MUL:
		{
			const u32 s = ReadReg(in.o[0].reg, w);
			const u32 d = ReadReg(in.o[1].reg, w);
			u32 r;
			if (in.op == OP_MULU)
				r = s * d;
			else
				r = static_cast<u32>(SignExtend(s, w) * SignExtend(d, w));
			WriteReg(in.o[1].reg, w * 2, r);
			SetNZ(r, w * 2);
			SetFlag(PSW_V, false);
			break;
		}

		case OP_DIVU:
		case OP_DIV:
		{
			const u32 s = ReadReg(in.o[0].reg, w);
			const u32 d = ReadReg(in.o[1].reg, w * 2);
			SetFlag(PSW_Z, s == 0);
			if (s == 0)
			{
				// Result unknown (guess: unchanged, overflow set).
				SetFlag(PSW_V, true);
				break;
			}
			u32 q, rem;
			if (in.op == OP_DIVU)
			{
				q = d / s;
				rem = d % s;
				SetFlag(PSW_M, (s & sign) != 0);
			}
			else
			{
				const s32 sd = SignExtend(d, w * 2), ss = SignExtend(s, w);
				q = static_cast<u32>(sd / ss);
				rem = static_cast<u32>(sd % ss);
				SetFlag(PSW_M, (sd < 0) != (ss < 0));
			}
			SetFlag(PSW_V, (q & ~mask) != 0 && in.op == OP_DIVU);
			WriteReg(in.o[1].reg, w * 2, ((rem & mask) << (w * 8)) | (q & mask));
			break;
		}

		case OP_MOVTOUSP:
			UserSP() = static_cast<u16>(ReadLoc(Resolve(in.o[0], 2), 2));
			SetNZ(UserSP(), 2);
			SetFlag(PSW_V, false);
			break;

		case OP_MOVFROMUSP:
			WriteLoc(Resolve(in.o[0], 2), 2, UserSP());
			SetNZ(UserSP(), 2);
			SetFlag(PSW_V, false);
			break;

		case OP_XORC:
			SetCtrl(in.o[1].reg, GetCtrl(in.o[1].reg) ^ in.o[0].value);
			break;

		case OP_LDCTX:
			if (m_unknown_logged++ < 16)
				Log("LDCTX at %06X not implemented", (m_pc - in.size) & 0xFFFFFF);
			break;

		case OP_MOVC:
		{
			const u32 v = ReadLoc(Resolve(in.o[0], w), w);
			const int c = in.o[1].reg;
			if (c == CTRL_PSW)
				SetCtrl(CTRL_PSW, static_cast<u16>(w == 1 ? ((m_psw & 0xFF00) | v) : v));
			else
				SetCtrl(c, static_cast<u16>(v));
			break;
		}

		case OP_MOVCFROM:
		{
			const int c = in.o[0].reg;
			const u32 v = c == CTRL_PSW ? m_psw : GetCtrl(c);
			WriteLoc(Resolve(in.o[1], 2), 2, v);
			break;
		}

		case OP_ANDC:
		case OP_ORC:
		{
			const u32 v = ReadLoc(Resolve(in.o[0], w), w);
			u16 psw = m_psw;
			if (in.o[1].reg == CTRL_CCR)
			{
				const u8 ccr = static_cast<u8>(in.op == OP_ANDC ? (psw & v) : (psw | v));
				psw = (psw & 0xFF00) | ccr;
			}
			else
			{
				// A byte immediate only reaches the low byte (guess).
				const u16 wide = w == 1 ? static_cast<u16>(in.op == OP_ANDC ? (v | 0xFF00) : v) : static_cast<u16>(v);
				psw = static_cast<u16>(in.op == OP_ANDC ? (psw & wide) : (psw | wide));
			}
			SetCtrl(CTRL_PSW, psw);
			break;
		}

		case OP_POPC:
		{
			const u16 v = Pop16();
			const int c = in.o[0].reg;
			SetCtrl(c, c == CTRL_PSW ? v : static_cast<u16>(v & 0xFF));
			break;
		}

		case OP_PUSHC:
		{
			const int c = in.o[0].reg;
			Push16(c == CTRL_PSW ? m_psw : GetCtrl(c));
			break;
		}

		case OP_SLEEP:
		case OP_STOP:
			m_sleeping = true;
			break;

		case OP_DADDX:
		case OP_DSUBX:
		{
			// Decimal with carry (guess: the name; ghidra-spc970 treats them as binary ADDX/SUBX).
			const Loc la = Resolve(in.o[0], w), lb = Resolve(in.o[1], w);
			const u32 s = ReadLoc(la, w), d = ReadLoc(lb, w);
			u32 r = 0;
			int carry = Flag(PSW_X) ? 1 : 0;
			if (in.op == OP_DSUBX)
				carry = carry ? 0 : 1; // borrow
			for (int i = 0; i < w * 2; i++)
			{
				int a = (d >> (i * 4)) & 15, b = (s >> (i * 4)) & 15, n;
				if (in.op == OP_DADDX)
				{
					n = a + b + carry;
					carry = n > 9;
					if (carry)
						n -= 10;
				}
				else
				{
					n = a - b - carry;
					carry = n < 0;
					if (carry)
						n += 10;
				}
				r |= static_cast<u32>(n & 15) << (i * 4);
			}
			WriteLoc(lb, w, r);
			SetFlag(PSW_X, in.op == OP_DADDX ? carry : !carry);
			if (r != 0)
				SetFlag(PSW_Z, false);
			break;
		}

		case OP_XCH:
		{
			const Loc l = Resolve(in.o[0], w);
			const u32 v = ReadLoc(l, w);
			WriteLoc(l, w, ReadReg(in.o[1].reg, w));
			WriteReg(in.o[1].reg, w, v);
			break;
		}

		case OP_MOVA:
		{
			// Effective address of a memory operand (guess; ghidra-spc970 loads the value).
			const Loc l = Resolve(in.o[0], w);
			const u32 v = l.kind == 1 ? (l.addr & 0xFFFF) : ReadLoc(l, w);
			WriteReg(in.o[1].reg, 2, v);
			break;
		}

		case OP_MOVX:
		case OP_MOVXU:
		{
			const u32 v = ReadLoc(Resolve(in.o[0], w), w);
			const u32 r = in.op == OP_MOVX ? static_cast<u32>(SignExtend(v, w)) : v;
			WriteReg(in.o[1].reg, in.bit, r);
			SetNZ(r, in.bit);
			SetFlag(PSW_V, false);
			break;
		}

		case OP_TRAPA:
		{
			// One descending vector table: TRAPA #n uses the entry at 0xFFFFFC - 4n (#0 is the reset vector, the
			// kernel's services are #0x48-#0x9D in the 0xFFFD88 table). Same frame as an interrupt, IM unchanged,
			// interrupts disabled: the services enable them only around their long parts (EI ... DI at FFD98A in
			// 1.08J, the dispatcher's EI NOP DI at FFCAEC). With I left set, an interrupt that sets an event flag
			// in the middle of wait_flg broke the kernel's task ring and the S command task never ran again.
			const u32 vector = (RESET_VECTOR - 4 * in.o[0].value) & 0xFFFFFF;
			const u16 old = m_psw;
			SetPSW((m_psw | PSW_S) & ~PSW_I);
			Push16(old);
			Push16(static_cast<u16>(m_pc >> 16));
			Push16(static_cast<u16>(m_pc));
			m_pc = (m_bus.Read16(vector) | (m_bus.Read8(vector + 2) << 16)) & 0xFFFFFF;
			break;
		}

		case OP_TJSR:
		case OP_TRAPE:
		default:
		{
			std::string t;
			Disassemble(m_bus, (m_pc - in.size) & 0xFFFFFF, &t);
			Log("not implemented at %06X: %s", (m_pc - in.size) & 0xFFFFFF, t.c_str());
			m_crashed = true;
			break;
		}
	}
}

void SPC970::SaveState(State& s) const
{
	std::memcpy(s.banks, m_banks, sizeof(m_banks));
	std::memcpy(s.r, m_r, sizeof(m_r));
	s.bank = static_cast<u8>(m_bank);
	s.pc = m_pc;
	s.psw = m_psw;
	s.dp = m_dp;
	s.ep = m_ep;
	s.tp = m_tp;
	s.utp = m_utp;
	s.other_sp = m_other_sp;
	s.sleeping = m_sleeping;
	s.total_cycles = m_total_cycles;
}

void SPC970::LoadState(const State& s)
{
	std::memcpy(m_banks, s.banks, sizeof(m_banks));
	std::memcpy(m_r, s.r, sizeof(m_r));
	m_bank = s.bank % NUM_BANKS;
	m_pc = s.pc;
	m_psw = s.psw;
	m_dp = s.dp;
	m_ep = s.ep;
	m_tp = s.tp;
	m_utp = s.utp;
	m_other_sp = s.other_sp;
	m_sleeping = s.sleeping != 0;
	m_total_cycles = s.total_cycles;
}

void SPC970::DoState(StateStream& s)
{
	s.Marker(0x53504339); // "SPC9"
	s.Do(m_r);
	s.Do(m_banks);
	s.Do(m_bank);
	s.Do(m_other_sp);
	s.Do(m_pc);
	s.Do(m_psw);
	s.Do(m_dp);
	s.Do(m_ep);
	s.Do(m_tp);
	s.Do(m_utp);
	s.Do(m_irq_vector);
	s.Do(m_irq_level);
	s.Do(m_sleeping);
	s.Do(m_crashed);
	s.Do(m_idle);
	s.Do(m_total_cycles);
}
