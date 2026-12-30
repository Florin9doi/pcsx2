// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "FRDisasm.h"

#include "fmt/format.h"

namespace DVRP
{
	static const char* const s_cc[16] = {"ra", "no", "eq", "ne", "c", "nc", "n", "p", "v", "nv", "lt", "ge", "le", "gt", "ls", "hi"};
	static const char* const s_dr[16] = {"tbr", "rp", "ssp", "usp", "mdh", "mdl", "dr6", "dr7", "dr8", "dr9", "dr10", "dr11",
		"dr12", "dr13", "dr14", "dr15"};

	static s32 Sx(u32 v, u32 bits)
	{
		const u32 m = 1u << (bits - 1);
		return static_cast<s32>((v ^ m) - m);
	}

	static std::string RegList(u32 mask, u32 first, bool reverse)
	{
		std::string s;
		for (u32 i = 0; i < 8; i++)
		{
			if (!(mask & (1u << i)))
				continue;
			if (!s.empty())
				s += ",";
			s += fmt::format("r{}", reverse ? first - i : first + i);
		}
		return s;
	}

	std::string FRDisassemble(u16 (*fetch)(void* opaque, u32 addr), void* opaque, u32 pc, u32* length)
	{
		const u32 w = fetch(opaque, pc);
		const u32 op1 = w >> 12, op2 = (w >> 8) & 15, rj = (w >> 4) & 15, ri = w & 15, u4 = rj, imm8 = w & 0xFF;
		*length = 2;

		switch (op1)
		{
			case 0x0:
				switch (op2)
				{
					case 0x0: return fmt::format("ld @(r13,r{}),r{}", rj, ri);
					case 0x1: return fmt::format("lduh @(r13,r{}),r{}", rj, ri);
					case 0x2: return fmt::format("ldub @(r13,r{}),r{}", rj, ri);
					case 0x3: return fmt::format("ld @(r15,{:#x}),r{}", u4 * 4, ri);
					case 0x4: return fmt::format("ld @r{},r{}", rj, ri);
					case 0x5: return fmt::format("lduh @r{},r{}", rj, ri);
					case 0x6: return fmt::format("ldub @r{},r{}", rj, ri);
					case 0x7:
						if (rj == 0) return fmt::format("ld @r15+,r{}", ri);
						if (rj == 1) return fmt::format("mov r{},ps", ri);
						if (rj == 8) return fmt::format("ld @r15+,{}", s_dr[ri]);
						if (rj == 9 && ri == 0) return "ld @r15+,ps";
						break;
					case 0x8: return fmt::format("dmov @{:#x},r13", imm8 * 4);
					case 0x9: return fmt::format("dmovh @{:#x},r13", imm8 * 2);
					case 0xA: return fmt::format("dmovb @{:#x},r13", imm8);
					case 0xB: return fmt::format("dmov @{:#x},@-r15", imm8 * 4);
					case 0xC: return fmt::format("dmov @{:#x},@r13+", imm8 * 4);
					case 0xD: return fmt::format("dmovh @{:#x},@r13+", imm8 * 2);
					case 0xE: return fmt::format("dmovb @{:#x},@r13+", imm8);
					case 0xF: return fmt::format("enter #{:#x}", imm8 * 4);
				}
				break;
			case 0x1:
				switch (op2)
				{
					case 0x0: return fmt::format("st r{},@(r13,r{})", ri, rj);
					case 0x1: return fmt::format("sth r{},@(r13,r{})", ri, rj);
					case 0x2: return fmt::format("stb r{},@(r13,r{})", ri, rj);
					case 0x3: return fmt::format("st r{},@(r15,{:#x})", ri, u4 * 4);
					case 0x4: return fmt::format("st r{},@r{}", ri, rj);
					case 0x5: return fmt::format("sth r{},@r{}", ri, rj);
					case 0x6: return fmt::format("stb r{},@r{}", ri, rj);
					case 0x7:
						if (rj == 0) return fmt::format("st r{},@-r15", ri);
						if (rj == 1) return fmt::format("mov ps,r{}", ri);
						if (rj == 8) return fmt::format("st {},@-r15", s_dr[ri]);
						if (rj == 9 && ri == 0) return "st ps,@-r15";
						break;
					case 0x8: return fmt::format("dmov r13,@{:#x}", imm8 * 4);
					case 0x9: return fmt::format("dmovh r13,@{:#x}", imm8 * 2);
					case 0xA: return fmt::format("dmovb r13,@{:#x}", imm8);
					case 0xB: return fmt::format("dmov @r15+,@{:#x}", imm8 * 4);
					case 0xC: return fmt::format("dmov @r13+,@{:#x}", imm8 * 4);
					case 0xD: return fmt::format("dmovh @r13+,@{:#x}", imm8 * 2);
					case 0xE: return fmt::format("dmovb @r13+,@{:#x}", imm8);
					case 0xF: return fmt::format("int #{:#x}", imm8);
				}
				break;
			case 0x2: return fmt::format("ld @(r14,{:#x}),r{}", Sx((w >> 4) & 0xFF, 8) * 4, ri);
			case 0x3: return fmt::format("st r{},@(r14,{:#x})", ri, Sx((w >> 4) & 0xFF, 8) * 4);
			case 0x4: return fmt::format("lduh @(r14,{:#x}),r{}", Sx((w >> 4) & 0xFF, 8) * 2, ri);
			case 0x5: return fmt::format("sth r{},@(r14,{:#x})", ri, Sx((w >> 4) & 0xFF, 8) * 2);
			case 0x6: return fmt::format("ldub @(r14,{:#x}),r{}", Sx((w >> 4) & 0xFF, 8), ri);
			case 0x7: return fmt::format("stb r{},@(r14,{:#x})", ri, Sx((w >> 4) & 0xFF, 8));
			case 0x8:
				switch (op2)
				{
					case 0x0: return fmt::format("bandl #{},@r{}", u4, ri);
					case 0x1: return fmt::format("bandh #{},@r{}", u4, ri);
					case 0x2: return fmt::format("and r{},r{}", rj, ri);
					case 0x3: return fmt::format("andccr #{:#x}", imm8);
					case 0x4: return fmt::format("and r{},@r{}", rj, ri);
					case 0x5: return fmt::format("andh r{},@r{}", rj, ri);
					case 0x6: return fmt::format("andb r{},@r{}", rj, ri);
					case 0x7: return fmt::format("stilm #{:#x}", imm8);
					case 0x8: return fmt::format("btstl #{},@r{}", u4, ri);
					case 0x9: return fmt::format("btsth #{},@r{}", u4, ri);
					case 0xA: return fmt::format("xchb @r{},r{}", rj, ri);
					case 0xB: return fmt::format("mov r{},r{}", rj, ri);
					case 0xC: return fmt::format("ldm0 ({})", RegList(imm8, 0, false));
					case 0xD: return fmt::format("ldm1 ({})", RegList(imm8, 8, false));
					case 0xE: return fmt::format("stm0 ({})", RegList(imm8, 7, true));
					case 0xF: return fmt::format("stm1 ({})", RegList(imm8, 15, true));
				}
				break;
			case 0x9:
				if (op2 == 0x7)
				{
					static const char* const names[12] = {"jmp", "call", "ret", "reti", "div0s", "div0u", "div1", "div2", "extsb",
						"extub", "extsh", "extuh"};
					if (rj >= 12 || ((rj == 2 || rj == 3) && ri))
						break;
					if (rj == 2 || rj == 3)
						return names[rj];
					if (rj < 2)
						return fmt::format("{} @r{}", names[rj], ri);
					return fmt::format("{} r{}", names[rj], ri);
				}
				if (op2 == 0xF)
				{
					if (rj == 8)
					{
						const u32 i32 = (static_cast<u32>(fetch(opaque, pc + 2)) << 16) | fetch(opaque, pc + 4);
						*length = 6;
						return fmt::format("ldi:32 #{:#x},r{}", i32, ri);
					}
					if (rj >= 0xC)
					{
						static const char* const names[4] = {"copop", "copld", "copst", "copsv"};
						const u32 x = fetch(opaque, pc + 2);
						*length = 4;
						return fmt::format("{} #{},#{:#x},{},{}", names[rj - 0xC], ri, x >> 8, (x >> 4) & 15, x & 15);
					}
					if (rj == 0) return fmt::format("jmp:d @r{}", ri);
					if (rj == 1) return fmt::format("call:d @r{}", ri);
					if (ri)
						break;
					switch (rj)
					{
						case 2: return "ret:d";
						case 3: return "inte";
						case 6: return "div3";
						case 7: return "div4s";
						case 9: return "leave";
						case 0xA: return "nop";
					}
					break;
				}
				if (op2 == 0xB)
				{
					const u32 i20 = (u4 << 16) | fetch(opaque, pc + 2);
					*length = 4;
					return fmt::format("ldi:20 #{:#x},r{}", i20, ri);
				}
				switch (op2)
				{
					case 0x0: return fmt::format("borl #{},@r{}", u4, ri);
					case 0x1: return fmt::format("borh #{},@r{}", u4, ri);
					case 0x2: return fmt::format("or r{},r{}", rj, ri);
					case 0x3: return fmt::format("orccr #{:#x}", imm8);
					case 0x4: return fmt::format("or r{},@r{}", rj, ri);
					case 0x5: return fmt::format("orh r{},@r{}", rj, ri);
					case 0x6: return fmt::format("orb r{},@r{}", rj, ri);
					case 0x8: return fmt::format("beorl #{},@r{}", u4, ri);
					case 0x9: return fmt::format("beorh #{},@r{}", u4, ri);
					case 0xA: return fmt::format("eor r{},r{}", rj, ri);
					case 0xC: return fmt::format("eor r{},@r{}", rj, ri);
					case 0xD: return fmt::format("eorh r{},@r{}", rj, ri);
					case 0xE: return fmt::format("eorb r{},@r{}", rj, ri);
				}
				break;
			case 0xA:
			{
				const s32 m4 = static_cast<s32>(u4) - 16;
				switch (op2)
				{
					case 0x0: return fmt::format("addn #{},r{}", u4, ri);
					case 0x1: return fmt::format("addn2 #{},r{}", m4, ri);
					case 0x2: return fmt::format("addn r{},r{}", rj, ri);
					case 0x3: return fmt::format("addsp #{}", Sx(imm8, 8) * 4);
					case 0x4: return fmt::format("add #{},r{}", u4, ri);
					case 0x5: return fmt::format("add2 #{},r{}", m4, ri);
					case 0x6: return fmt::format("add r{},r{}", rj, ri);
					case 0x7: return fmt::format("addc r{},r{}", rj, ri);
					case 0x8: return fmt::format("cmp #{},r{}", u4, ri);
					case 0x9: return fmt::format("cmp2 #{},r{}", m4, ri);
					case 0xA: return fmt::format("cmp r{},r{}", rj, ri);
					case 0xB: return fmt::format("mulu r{},r{}", rj, ri);
					case 0xC: return fmt::format("sub r{},r{}", rj, ri);
					case 0xD: return fmt::format("subc r{},r{}", rj, ri);
					case 0xE: return fmt::format("subn r{},r{}", rj, ri);
					case 0xF: return fmt::format("mul r{},r{}", rj, ri);
				}
				break;
			}
			case 0xB:
				switch (op2)
				{
					case 0x0: return fmt::format("lsr #{},r{}", u4, ri);
					case 0x1: return fmt::format("lsr2 #{},r{}", u4, ri);
					case 0x2: return fmt::format("lsr r{},r{}", rj, ri);
					case 0x3: return fmt::format("mov r{},{}", ri, s_dr[rj]);
					case 0x4: return fmt::format("lsl #{},r{}", u4, ri);
					case 0x5: return fmt::format("lsl2 #{},r{}", u4, ri);
					case 0x6: return fmt::format("lsl r{},r{}", rj, ri);
					case 0x7: return fmt::format("mov {},r{}", s_dr[rj], ri);
					case 0x8: return fmt::format("asr #{},r{}", u4, ri);
					case 0x9: return fmt::format("asr2 #{},r{}", u4, ri);
					case 0xA: return fmt::format("asr r{},r{}", rj, ri);
					case 0xB: return fmt::format("muluh r{},r{}", rj, ri);
					case 0xC: return fmt::format("ldres @r{}+,#{}", ri, u4);
					case 0xD: return fmt::format("stres #{},@r{}+", u4, ri);
					case 0xF: return fmt::format("mulh r{},r{}", rj, ri);
				}
				break;
			case 0xC: return fmt::format("ldi:8 #{:#x},r{}", (w >> 4) & 0xFF, ri);
			case 0xD: return fmt::format("call{} {:#x}", (w & 0x800) ? ":d" : "", pc + 2 + Sx(w & 0x7FF, 11) * 2);
			case 0xE: return fmt::format("b{} {:#x}", s_cc[op2], pc + 2 + Sx(imm8, 8) * 2);
			case 0xF: return fmt::format("b{}:d {:#x}", s_cc[op2], pc + 2 + Sx(imm8, 8) * 2);
		}
		return fmt::format(".word {:#06x}", w);
	}
} // namespace DVRP
