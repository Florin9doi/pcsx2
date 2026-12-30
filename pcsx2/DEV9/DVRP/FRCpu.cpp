// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "FRCpu.h"

namespace DVRP
{
	static constexpr u32 TBR_RESET = 0x000FFC00;
	static constexpr u32 ILM_RESET = 0x0F;

	static inline s32 SignExtend(u32 v, u32 bits)
	{
		const u32 m = 1u << (bits - 1);
		return static_cast<s32>((v ^ m) - m);
	}

	FRCpu::FRCpu(FRBus& bus)
		: m_bus(bus)
	{
	}

	void FRCpu::Reset()
	{
		ResetTo(0);
		m_pc = m_bus.Read32(m_tbr + 0x3FC - 4 * VEC_RESET);
	}

	void FRCpu::ResetTo(u32 pc)
	{
		for (u32& r : m_r)
			r = 0;
		m_tbr = TBR_RESET;
		m_rp = m_ssp = m_usp = m_mdh = m_mdl = 0;
		m_c = m_v = m_z = m_n = m_i = m_s = 0;
		m_t = m_d0 = m_d1 = 0;
		m_ilm = ILM_RESET;
		m_pc = pc;
		m_irq_level = 31;
		m_in_delay_slot = false;
	}

	u8 FRCpu::GetCCR() const
	{
		return static_cast<u8>(m_c | (m_v << 1) | (m_z << 2) | (m_n << 3) | (m_i << 4) | (m_s << 5));
	}

	void FRCpu::SetCCR(u8 ccr)
	{
		m_c = ccr & 1;
		m_v = (ccr >> 1) & 1;
		m_z = (ccr >> 2) & 1;
		m_n = (ccr >> 3) & 1;
		m_i = (ccr >> 4) & 1;
		SetS((ccr >> 5) & 1);
	}

	void FRCpu::SetS(bool s)
	{
		if (s == static_cast<bool>(m_s))
			return;
		if (m_s)
		{
			m_usp = m_r[15];
			m_r[15] = m_ssp;
		}
		else
		{
			m_ssp = m_r[15];
			m_r[15] = m_usp;
		}
		m_s = s;
	}

	u32 FRCpu::GetPS() const
	{
		return GetCCR() | (m_t << 8) | (m_d0 << 9) | (m_d1 << 10) | (static_cast<u32>(m_ilm) << 16);
	}

	void FRCpu::SetPS(u32 ps)
	{
		SetCCR(ps & 0x3F);
		m_t = (ps >> 8) & 1;
		m_d0 = (ps >> 9) & 1;
		m_d1 = (ps >> 10) & 1;
		m_ilm = (ps >> 16) & 0x1F;
	}

	u32 FRCpu::GetDedicated(u32 i) const
	{
		switch (i)
		{
			case 0: return m_tbr;
			case 1: return m_rp;
			case 2: return m_s ? m_ssp : m_r[15];
			case 3: return m_s ? m_r[15] : m_usp;
			case 4: return m_mdh;
			case 5: return m_mdl;
			default: return 0;
		}
	}

	void FRCpu::SetDedicated(u32 i, u32 value)
	{
		switch (i)
		{
			case 0: m_tbr = value; break;
			case 1: m_rp = value; break;
			case 2:
				if (m_s)
					m_ssp = value;
				else
					m_r[15] = value;
				break;
			case 3:
				if (m_s)
					m_r[15] = value;
				else
					m_usp = value;
				break;
			case 4: m_mdh = value; break;
			case 5: m_mdl = value; break;
			default: break;
		}
	}

	void FRCpu::GetState(State& st) const
	{
		for (int i = 0; i < 16; i++)
			st.r[i] = m_r[i];
		st.pc = m_pc;
		st.tbr = m_tbr;
		st.rp = m_rp;
		st.ssp = GetDedicated(2);
		st.usp = GetDedicated(3);
		st.mdh = m_mdh;
		st.mdl = m_mdl;
		st.ps = GetPS();
		st.cycles = m_cycles;
	}

	void FRCpu::SetState(const State& st)
	{
		m_s = 0;
		for (int i = 0; i < 16; i++)
			m_r[i] = st.r[i];
		m_ssp = st.ssp;
		m_usp = st.usp;
		m_r[15] = st.ssp;
		SetPS(st.ps); // switches r15 to USP when S is set
		m_r[15] = m_s ? st.usp : st.ssp;
		m_pc = st.pc;
		m_tbr = st.tbr;
		m_rp = st.rp;
		m_mdh = st.mdh;
		m_mdl = st.mdl;
		m_cycles = st.cycles;
		m_in_delay_slot = false;
	}

	// EIT: PS and the return address go to the system stack, S is cleared.
	void FRCpu::Exception(u32 vector, u32 return_pc)
	{
		const u32 ps = GetPS();
		SetS(false);
		m_r[15] -= 4;
		m_bus.Write32(m_r[15], ps);
		m_r[15] -= 4;
		m_bus.Write32(m_r[15], return_pc);
		m_pc = m_bus.Read32(m_tbr + 0x3FC - 4 * vector);
		m_cycles_left -= 6;
	}

	s32 FRCpu::Run(s32 cycles)
	{
		m_cycles_left = cycles;
		while (m_cycles_left > 0)
		{
			// User interrupts: level 16 (highest) to 30, accepted when I is set and the level is below ILM.
			if (m_irq_level < m_ilm && m_i)
			{
				const u32 level = m_irq_level;
				Exception(m_irq_vector, m_pc);
				m_ilm = static_cast<u8>(level);
				// The controller re-evaluates the request when the handler clears the source.
			}
			if (trace_hook)
				trace_hook(trace_opaque, m_pc);
			Execute();
		}
		const s32 ran = cycles - m_cycles_left;
		m_cycles += ran;
		return ran;
	}

	bool FRCpu::Condition(u32 cc) const
	{
		switch (cc & 15)
		{
			case 0: return true; // ra
			case 1: return false; // no
			case 2: return m_z; // eq
			case 3: return !m_z; // ne
			case 4: return m_c; // c
			case 5: return !m_c; // nc
			case 6: return m_n; // n
			case 7: return !m_n; // p
			case 8: return m_v; // v
			case 9: return !m_v; // nv
			case 10: return m_v ^ m_n; // lt
			case 11: return !(m_v ^ m_n); // ge
			case 12: return (m_v ^ m_n) | m_z; // le
			case 13: return !((m_v ^ m_n) | m_z); // gt
			case 14: return m_c | m_z; // ls
			default: return !(m_c | m_z); // hi
		}
	}

	u32 FRCpu::Add(u32 a, u32 b, u32 carry_in)
	{
		const u64 r = static_cast<u64>(a) + b + carry_in;
		const u32 res = static_cast<u32>(r);
		m_c = static_cast<u8>(r >> 32);
		m_v = ((~(a ^ b) & (a ^ res)) >> 31) & 1;
		return res;
	}

	u32 FRCpu::Sub(u32 a, u32 b, u32 carry_in)
	{
		const u32 res = a - b - carry_in;
		m_c = (static_cast<u64>(a) < static_cast<u64>(b) + carry_in);
		m_v = (((a ^ b) & (a ^ res)) >> 31) & 1;
		return res;
	}

	void FRCpu::ExecuteDelaySlot()
	{
		m_in_delay_slot = true;
		Execute();
		m_in_delay_slot = false;
	}

	void FRCpu::Execute()
	{
		const u32 pc = m_pc;
		const u16 op = m_bus.Fetch16(pc);
		m_pc = pc + 2;
		m_cycles_left -= 1;

		const u32 op1 = op >> 12;
		const u32 op2 = (op >> 8) & 15;
		const u32 rj = (op >> 4) & 15;
		const u32 ri = op & 15;
		const u32 u4 = rj;
		const u32 imm8 = op & 0xFF;
		u32* const r = m_r;

		switch (op1)
		{
			case 0x0:
				switch (op2)
				{
					case 0x0: r[ri] = m_bus.Read32(r[13] + r[rj]); return; // ld @(r13,rj),ri
					case 0x1: r[ri] = m_bus.Read16(r[13] + r[rj]); return; // lduh
					case 0x2: r[ri] = m_bus.Read8(r[13] + r[rj]); return; // ldub
					case 0x3: r[ri] = m_bus.Read32(r[15] + u4 * 4); return; // ld @(r15,udisp6),ri
					case 0x4: r[ri] = m_bus.Read32(r[rj]); return; // ld @rj,ri
					case 0x5: r[ri] = m_bus.Read16(r[rj]); return; // lduh @rj,ri
					case 0x6: r[ri] = m_bus.Read8(r[rj]); return; // ldub @rj,ri
					case 0x7:
						switch (rj)
						{
							case 0x0: // ld @r15+,ri
							{
								const u32 v = m_bus.Read32(r[15]);
								if (ri != 15)
									r[15] += 4;
								r[ri] = v;
								return;
							}
							case 0x1: SetPS(r[ri]); return; // mov ri,ps
							case 0x8: // ld @r15+,rs
							{
								const u32 v = m_bus.Read32(r[15]);
								r[15] += 4;
								SetDedicated(ri, v);
								return;
							}
							case 0x9: // ld @r15+,ps
							{
								const u32 v = m_bus.Read32(r[15]);
								r[15] += 4;
								SetPS(v);
								return;
							}
						}
						break;
					case 0x8: r[13] = m_bus.Read32(imm8 * 4); return; // dmov @dir10,r13
					case 0x9: r[13] = m_bus.Read16(imm8 * 2); return; // dmovh @dir9,r13
					case 0xA: r[13] = m_bus.Read8(imm8); return; // dmovb @dir8,r13
					case 0xB: // dmov @dir10,@-r15
					{
						const u32 v = m_bus.Read32(imm8 * 4);
						r[15] -= 4;
						m_bus.Write32(r[15], v);
						return;
					}
					case 0xC: m_bus.Write32(r[13], m_bus.Read32(imm8 * 4)); r[13] += 4; return; // dmov @dir10,@r13+
					case 0xD: m_bus.Write16(r[13], m_bus.Read16(imm8 * 2)); r[13] += 2; return; // dmovh @dir9,@r13+
					case 0xE: m_bus.Write8(r[13], m_bus.Read8(imm8)); r[13] += 1; return; // dmovb @dir8,@r13+
					case 0xF: // enter #u10
					{
						const u32 tmp = r[15] - 4;
						m_bus.Write32(tmp, r[14]);
						r[14] = tmp;
						r[15] -= imm8 * 4;
						return;
					}
				}
				break;

			case 0x1:
				switch (op2)
				{
					case 0x0: m_bus.Write32(r[13] + r[rj], r[ri]); return; // st ri,@(r13,rj)
					case 0x1: m_bus.Write16(r[13] + r[rj], static_cast<u16>(r[ri])); return;
					case 0x2: m_bus.Write8(r[13] + r[rj], static_cast<u8>(r[ri])); return;
					case 0x3: m_bus.Write32(r[15] + u4 * 4, r[ri]); return; // st ri,@(r15,udisp6)
					case 0x4: m_bus.Write32(r[rj], r[ri]); return; // st ri,@rj
					case 0x5: m_bus.Write16(r[rj], static_cast<u16>(r[ri])); return;
					case 0x6: m_bus.Write8(r[rj], static_cast<u8>(r[ri])); return;
					case 0x7:
						switch (rj)
						{
							case 0x0: // st ri,@-r15
							{
								const u32 v = r[ri];
								r[15] -= 4;
								m_bus.Write32(r[15], v);
								return;
							}
							case 0x1: r[ri] = GetPS(); return; // mov ps,ri
							case 0x8: // st rs,@-r15
							{
								const u32 v = GetDedicated(ri);
								r[15] -= 4;
								m_bus.Write32(r[15], v);
								return;
							}
							case 0x9: // st ps,@-r15
								r[15] -= 4;
								m_bus.Write32(r[15], GetPS());
								return;
						}
						break;
					case 0x8: m_bus.Write32(imm8 * 4, r[13]); return; // dmov r13,@dir10
					case 0x9: m_bus.Write16(imm8 * 2, static_cast<u16>(r[13])); return;
					case 0xA: m_bus.Write8(imm8, static_cast<u8>(r[13])); return;
					case 0xB: m_bus.Write32(imm8 * 4, m_bus.Read32(r[15])); r[15] += 4; return; // dmov @r15+,@dir10
					case 0xC: m_bus.Write32(imm8 * 4, m_bus.Read32(r[13])); r[13] += 4; return; // dmov @r13+,@dir10
					case 0xD: m_bus.Write16(imm8 * 2, m_bus.Read16(r[13])); r[13] += 2; return;
					case 0xE: m_bus.Write8(imm8, m_bus.Read8(r[13])); r[13] += 1; return;
					case 0xF: // int #imm8
						Exception(imm8, m_pc);
						m_i = 0;
						return;
				}
				break;

			case 0x2: r[ri] = m_bus.Read32(r[14] + SignExtend((op >> 4) & 0xFF, 8) * 4); return; // ld @(r14,disp10),ri
			case 0x3: m_bus.Write32(r[14] + SignExtend((op >> 4) & 0xFF, 8) * 4, r[ri]); return;
			case 0x4: r[ri] = m_bus.Read16(r[14] + SignExtend((op >> 4) & 0xFF, 8) * 2); return; // lduh @(r14,disp9),ri
			case 0x5: m_bus.Write16(r[14] + SignExtend((op >> 4) & 0xFF, 8) * 2, static_cast<u16>(r[ri])); return;
			case 0x6: r[ri] = m_bus.Read8(r[14] + SignExtend((op >> 4) & 0xFF, 8)); return; // ldub @(r14,disp8),ri
			case 0x7: m_bus.Write8(r[14] + SignExtend((op >> 4) & 0xFF, 8), static_cast<u8>(r[ri])); return;

			case 0x8:
				switch (op2)
				{
					case 0x0: m_bus.Write8(r[ri], m_bus.Read8(r[ri]) & (u4 | 0xF0)); m_cycles_left--; return; // bandl
					case 0x1: m_bus.Write8(r[ri], m_bus.Read8(r[ri]) & ((u4 << 4) | 0x0F)); m_cycles_left--; return; // bandh
					case 0x2: r[ri] &= r[rj]; SetNZ(r[ri]); return; // and rj,ri
					case 0x3: SetCCR(GetCCR() & imm8); return; // andccr
					case 0x4: // and rj,@ri
					{
						const u32 v = m_bus.Read32(r[ri]) & r[rj];
						SetNZ(v);
						m_bus.Write32(r[ri], v);
						return;
					}
					case 0x5: // andh
					{
						const u16 v = m_bus.Read16(r[ri]) & static_cast<u16>(r[rj]);
						m_n = v >> 15;
						m_z = (v == 0);
						m_bus.Write16(r[ri], v);
						return;
					}
					case 0x6: // andb
					{
						const u8 v = m_bus.Read8(r[ri]) & static_cast<u8>(r[rj]);
						m_n = v >> 7;
						m_z = (v == 0);
						m_bus.Write8(r[ri], v);
						return;
					}
					case 0x7: m_ilm = imm8 & 0x1F; return; // stilm
					case 0x8: m_z = (m_bus.Read8(r[ri]) & u4) == 0; m_n = 0; return; // btstl
					case 0x9: // btsth
					{
						const u8 v = m_bus.Read8(r[ri]) & (u4 << 4);
						m_z = (v == 0);
						m_n = v >> 7;
						return;
					}
					case 0xA: // xchb @rj,ri
					{
						const u32 tmp = r[ri];
						r[ri] = m_bus.Read8(r[rj]);
						m_bus.Write8(r[rj], static_cast<u8>(tmp));
						return;
					}
					case 0xB: r[ri] = r[rj]; return; // mov rj,ri
					case 0xC: // ldm0
						for (u32 i = 0; i < 8; i++)
						{
							if (imm8 & (1u << i))
							{
								r[i] = m_bus.Read32(r[15]);
								r[15] += 4;
								m_cycles_left--;
							}
						}
						return;
					case 0xD: // ldm1
						for (u32 i = 0; i < 7; i++)
						{
							if (imm8 & (1u << i))
							{
								r[8 + i] = m_bus.Read32(r[15]);
								r[15] += 4;
								m_cycles_left--;
							}
						}
						if (imm8 & 0x80)
							r[15] = m_bus.Read32(r[15]);
						return;
					case 0xE: // stm0: bit 0 is r7 ... bit 7 is r0
						for (u32 i = 0; i < 8; i++)
						{
							if (imm8 & (1u << i))
							{
								r[15] -= 4;
								m_bus.Write32(r[15], r[7 - i]);
								m_cycles_left--;
							}
						}
						return;
					case 0xF: // stm1: bit 0 is r15 ... bit 7 is r8
						for (u32 i = 0; i < 8; i++)
						{
							if (imm8 & (1u << i))
							{
								const u32 v = r[15 - i];
								r[15] -= 4;
								m_bus.Write32(r[15], v);
								m_cycles_left--;
							}
						}
						return;
				}
				break;

			case 0x9:
				switch (op2)
				{
					case 0x0: m_bus.Write8(r[ri], m_bus.Read8(r[ri]) | u4); m_cycles_left--; return; // borl
					case 0x1: m_bus.Write8(r[ri], m_bus.Read8(r[ri]) | (u4 << 4)); m_cycles_left--; return; // borh
					case 0x2: r[ri] |= r[rj]; SetNZ(r[ri]); return; // or
					case 0x3: SetCCR(GetCCR() | imm8); return; // orccr
					case 0x4: // or rj,@ri
					{
						const u32 v = m_bus.Read32(r[ri]) | r[rj];
						SetNZ(v);
						m_bus.Write32(r[ri], v);
						return;
					}
					case 0x5:
					{
						const u16 v = m_bus.Read16(r[ri]) | static_cast<u16>(r[rj]);
						m_n = v >> 15;
						m_z = (v == 0);
						m_bus.Write16(r[ri], v);
						return;
					}
					case 0x6:
					{
						const u8 v = m_bus.Read8(r[ri]) | static_cast<u8>(r[rj]);
						m_n = v >> 7;
						m_z = (v == 0);
						m_bus.Write8(r[ri], v);
						return;
					}
					case 0x7:
						switch (rj)
						{
							case 0x0: m_pc = r[ri]; return; // jmp @ri
							case 0x1: m_rp = m_pc; m_pc = r[ri]; return; // call @ri
							case 0x2:
								if (ri)
									break;
								m_pc = m_rp; // ret
								return;
							case 0x3: // reti
							{
								if (ri)
									break;
								const u32 new_pc = m_bus.Read32(r[15]);
								r[15] += 4;
								const u32 ps = m_bus.Read32(r[15]);
								r[15] += 4;
								SetPS(ps);
								m_pc = new_pc;
								m_cycles_left -= 3;
								return;
							}
							case 0x4: // div0s
								m_d0 = m_mdl >> 31;
								m_d1 = m_d0 ^ (r[ri] >> 31);
								m_mdh = m_d0 ? 0xFFFFFFFF : 0;
								return;
							case 0x5: m_d0 = m_d1 = 0; m_mdh = 0; return; // div0u
							case 0x6: // div1
							{
								m_mdh = (m_mdh << 1) | (m_mdl >> 31);
								m_mdl <<= 1;
								u32 tmp;
								if (m_d1)
								{
									tmp = m_mdh + r[ri];
									m_c = tmp < m_mdh;
								}
								else
								{
									tmp = m_mdh - r[ri];
									m_c = m_mdh < r[ri];
								}
								if (!(m_d0 ^ m_d1 ^ m_c))
								{
									m_mdh = tmp;
									m_mdl |= 1;
								}
								m_z = (m_mdh == 0);
								return;
							}
							case 0x7: // div2
							{
								u32 tmp;
								if (m_d1)
								{
									tmp = m_mdh + r[ri];
									m_c = tmp < m_mdh;
								}
								else
								{
									tmp = m_mdh - r[ri];
									m_c = m_mdh < r[ri];
								}
								if (tmp == 0)
								{
									m_z = 1;
									m_mdh = 0;
								}
								else
								{
									m_z = 0;
								}
								return;
							}
							case 0x8: r[ri] = static_cast<u32>(static_cast<s32>(static_cast<s8>(r[ri]))); return; // extsb
							case 0x9: r[ri] &= 0xFF; return; // extub
							case 0xA: r[ri] = static_cast<u32>(static_cast<s32>(static_cast<s16>(r[ri]))); return; // extsh
							case 0xB: r[ri] &= 0xFFFF; return; // extuh
						}
						break;
					case 0x8: m_bus.Write8(r[ri], m_bus.Read8(r[ri]) ^ u4); m_cycles_left--; return; // beorl
					case 0x9: m_bus.Write8(r[ri], m_bus.Read8(r[ri]) ^ (u4 << 4)); m_cycles_left--; return; // beorh
					case 0xA: r[ri] ^= r[rj]; SetNZ(r[ri]); return; // eor
					case 0xB: // ldi:20 #i20,ri
						r[ri] = (u4 << 16) | m_bus.Fetch16(m_pc);
						m_pc += 2;
						return;
					case 0xC:
					{
						const u32 v = m_bus.Read32(r[ri]) ^ r[rj];
						SetNZ(v);
						m_bus.Write32(r[ri], v);
						return;
					}
					case 0xD:
					{
						const u16 v = m_bus.Read16(r[ri]) ^ static_cast<u16>(r[rj]);
						m_n = v >> 15;
						m_z = (v == 0);
						m_bus.Write16(r[ri], v);
						return;
					}
					case 0xE:
					{
						const u8 v = m_bus.Read8(r[ri]) ^ static_cast<u8>(r[rj]);
						m_n = v >> 7;
						m_z = (v == 0);
						m_bus.Write8(r[ri], v);
						return;
					}
					case 0xF:
						switch (rj)
						{
							case 0x0: // jmp:d @ri
							{
								const u32 target = r[ri];
								ExecuteDelaySlot();
								m_pc = target;
								return;
							}
							case 0x1: // call:d @ri
							{
								const u32 target = r[ri];
								m_rp = pc + 4;
								ExecuteDelaySlot();
								m_pc = target;
								return;
							}
							case 0x2: // ret:d
							{
								if (ri)
									break;
								const u32 target = m_rp;
								ExecuteDelaySlot();
								m_pc = target;
								return;
							}
							case 0x3: // inte
								if (ri)
									break;
								Exception(VEC_INTE, m_pc);
								m_ilm = 4;
								return;
							case 0x6: // div3
								if (ri)
									break;
								if (m_z)
									m_mdl += 1;
								return;
							case 0x7: // div4s
								if (ri)
									break;
								if (m_d1)
									m_mdl = 0u - m_mdl;
								return;
							case 0x8: // ldi:32 #i32,ri
								r[ri] = (static_cast<u32>(m_bus.Fetch16(m_pc)) << 16) | m_bus.Fetch16(m_pc + 2);
								m_pc += 4;
								m_cycles_left -= 2;
								return;
							case 0x9: // leave
								if (ri)
									break;
								r[15] = r[14] + 4;
								r[14] = m_bus.Read32(r[15] - 4);
								return;
							case 0xA: // nop
								if (ri)
									break;
								return;
							case 0xC: // copop, copld, copst, copsv: no coprocessor on the MB91301
							case 0xD:
							case 0xE:
							case 0xF:
								Exception(VEC_COPROC_ABSENT, pc);
								return;
						}
						break;
				}
				break;

			case 0xA:
			{
				const u32 m4 = u4 | 0xFFFFFFF0u; // -16..-1
				switch (op2)
				{
					case 0x0: r[ri] += u4; return; // addn #u4
					case 0x1: r[ri] += m4; return; // addn2 #m4
					case 0x2: r[ri] += r[rj]; return; // addn rj,ri
					case 0x3: r[15] += SignExtend(imm8, 8) * 4; return; // addsp #s10
					case 0x4: r[ri] = Add(r[ri], u4, 0); SetNZ(r[ri]); return; // add #u4
					case 0x5: r[ri] = Add(r[ri], m4, 0); SetNZ(r[ri]); return; // add2 #m4
					case 0x6: r[ri] = Add(r[ri], r[rj], 0); SetNZ(r[ri]); return; // add
					case 0x7: r[ri] = Add(r[ri], r[rj], m_c); SetNZ(r[ri]); return; // addc
					case 0x8: SetNZ(Sub(r[ri], u4, 0)); return; // cmp #u4
					case 0x9: SetNZ(Sub(r[ri], m4, 0)); return; // cmp2 #m4
					case 0xA: SetNZ(Sub(r[ri], r[rj], 0)); return; // cmp
					case 0xB: // mulu
					{
						const u64 t = static_cast<u64>(r[rj]) * r[ri];
						m_mdl = static_cast<u32>(t);
						m_mdh = static_cast<u32>(t >> 32);
						m_n = m_mdh >> 31;
						m_z = (m_mdl == 0);
						m_v = (m_mdh != 0);
						m_cycles_left -= 4;
						return;
					}
					case 0xC: r[ri] = Sub(r[ri], r[rj], 0); SetNZ(r[ri]); return; // sub
					case 0xD: r[ri] = Sub(r[ri], r[rj], m_c); SetNZ(r[ri]); return; // subc
					case 0xE: r[ri] -= r[rj]; return; // subn
					case 0xF: // mul
					{
						const s64 t = static_cast<s64>(static_cast<s32>(r[rj])) * static_cast<s32>(r[ri]);
						m_mdl = static_cast<u32>(t);
						m_mdh = static_cast<u32>(static_cast<u64>(t) >> 32);
						m_n = m_mdl >> 31;
						m_z = (t == 0);
						m_v = (t > 0x7FFFFFFFLL || t < -0x80000000LL);
						m_cycles_left -= 4;
						return;
					}
				}
				break;
			}

			case 0xB:
			{
				auto shift_left = [this](u32 v, u32 s) {
					if (s)
					{
						m_c = (v >> (32 - s)) & 1;
						v <<= s;
					}
					else
						m_c = 0;
					SetNZ(v);
					return v;
				};
				auto shift_right = [this](u32 v, u32 s, bool arith) {
					if (s)
					{
						m_c = (v >> (s - 1)) & 1;
						v = arith ? static_cast<u32>(static_cast<s32>(v) >> s) : (v >> s);
					}
					else
						m_c = 0;
					SetNZ(v);
					return v;
				};
				switch (op2)
				{
					case 0x0: r[ri] = shift_right(r[ri], u4, false); return; // lsr #u4
					case 0x1: r[ri] = shift_right(r[ri], u4 + 16, false); return; // lsr2
					case 0x2: r[ri] = shift_right(r[ri], r[rj] & 31, false); return; // lsr rj
					case 0x3: SetDedicated(rj, r[ri]); return; // mov ri,rs
					case 0x4: r[ri] = shift_left(r[ri], u4); return; // lsl #u4
					case 0x5: r[ri] = shift_left(r[ri], u4 + 16); return; // lsl2
					case 0x6: r[ri] = shift_left(r[ri], r[rj] & 31); return; // lsl rj
					case 0x7: r[ri] = GetDedicated(rj); return; // mov rs,ri
					case 0x8: r[ri] = shift_right(r[ri], u4, true); return; // asr #u4
					case 0x9: r[ri] = shift_right(r[ri], u4 + 16, true); return; // asr2
					case 0xA: r[ri] = shift_right(r[ri], r[rj] & 31, true); return; // asr rj
					case 0xB: // muluh
						m_mdl = (r[rj] & 0xFFFF) * (r[ri] & 0xFFFF);
						m_n = m_mdl >> 31;
						m_z = (m_mdl == 0);
						m_cycles_left -= 2;
						return;
					case 0xC: r[ri] += 4; return; // ldres @ri+,#u4 (no resource bus here)
					case 0xD: r[ri] += 4; return; // stres #u4,@ri+
					case 0xF: // mulh
						m_mdl = static_cast<u32>(static_cast<s32>(static_cast<s16>(r[rj])) * static_cast<s16>(r[ri]));
						m_n = m_mdl >> 31;
						m_z = (m_mdl == 0);
						m_cycles_left -= 2;
						return;
				}
				break;
			}

			case 0xC: r[ri] = (op >> 4) & 0xFF; return; // ldi:8

			case 0xD: // call / call:d label12
			{
				const u32 target = m_pc + SignExtend(op & 0x7FF, 11) * 2;
				if (op & 0x800)
				{
					m_rp = pc + 4;
					ExecuteDelaySlot();
				}
				else
				{
					m_rp = m_pc;
				}
				m_pc = target;
				m_cycles_left--;
				return;
			}

			case 0xE: // bcc label9
				if (op == 0xE0FF)
				{
					// "bra ." (the idle loop of REALOS): nothing changes until an interrupt, skip the rest of the slice.
					m_pc = pc;
					m_cycles_left = 0;
					return;
				}
				if (Condition(op2))
				{
					m_pc = m_pc + SignExtend(imm8, 8) * 2;
					m_cycles_left--;
				}
				return;

			case 0xF: // bcc:d label9
			{
				const bool taken = Condition(op2);
				const u32 target = m_pc + SignExtend(imm8, 8) * 2;
				ExecuteDelaySlot();
				if (taken)
					m_pc = target;
				return;
			}
		}

		// Undefined instruction: the return address is the instruction itself.
		if (undefined_hook)
			undefined_hook(trace_opaque, pc, op);
		Exception(VEC_UNDEFINED, pc);
	}
} // namespace DVRP
