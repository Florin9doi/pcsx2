// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "CDVD/Mecha/RTCEEPROM.h"
#include "CDVD/Mecha/MechaBoard.h"

#include <cstdarg>
#include <cstdio>
#include <ctime>

#ifndef MECHA_STANDALONE
#include "common/Console.h"
#endif

using namespace Mecha;

void RTCEEPROM::Log(const char* fmt, ...) const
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
		DevCon.WriteLn("MechaCon: %s", buf);
#else
	else
		std::printf("MechaCon: %s\n", buf);
#endif
}

void RTCEEPROM::Reset(u8 reg_f, u8 reg_e)
{
	m_rtc_regs.fill(0);
	m_rtc_regs[0xE] = reg_e;
	m_rtc_regs[0xF] = reg_f;
	m_write_enabled = false;
}

namespace
{
	u8 ToBCD(int v) { return static_cast<u8>(((v / 10) << 4) | (v % 10)); }
	int FromBCD(u8 v) { return (v >> 4) * 10 + (v & 0xF); }
} // namespace

u8 RTCEEPROM::ReadRegister(int reg) const
{
	if (reg > 6)
		return m_rtc_regs[reg];
	if (rtc_read)
	{
		u8 regs[7];
		rtc_read(regs);
		return regs[reg];
	}
	const std::time_t now = std::time(nullptr) + m_rtc_offset;
	std::tm tm;
#ifdef _WIN32
	gmtime_s(&tm, &now);
#else
	gmtime_r(&now, &tm);
#endif
	switch (reg)
	{
		case 0: return ToBCD(tm.tm_sec);
		case 1: return ToBCD(tm.tm_min);
		case 2: return ToBCD(tm.tm_hour);
		case 3: return static_cast<u8>(tm.tm_wday);
		case 4: return ToBCD(tm.tm_mday);
		case 5: return ToBCD(tm.tm_mon + 1);
		default: return ToBCD(tm.tm_year % 100);
	}
}

void RTCEEPROM::WriteRegister(int reg, u8 value)
{
	if (reg > 6)
	{
		m_rtc_regs[reg] = value;
		return;
	}
	if (rtc_write)
	{
		rtc_write(reg, value);
		return;
	}
	// Change one field of the current time and keep the result as an offset to the host clock.
	const std::time_t host = std::time(nullptr);
	const std::time_t now = host + m_rtc_offset;
	std::tm tm;
#ifdef _WIN32
	gmtime_s(&tm, &now);
#else
	gmtime_r(&now, &tm);
#endif
	switch (reg)
	{
		case 0: tm.tm_sec = FromBCD(value & 0x7F); break;
		case 1: tm.tm_min = FromBCD(value & 0x7F); break;
		case 2: tm.tm_hour = FromBCD(value & 0x3F); break;
		case 3: return;
		case 4: tm.tm_mday = FromBCD(value & 0x3F); break;
		case 5: tm.tm_mon = FromBCD(value & 0x1F) - 1; break;
		default: tm.tm_year = 100 + FromBCD(value); break;
	}
	// timegm for a UTC struct tm.
	const int y = tm.tm_year + 1900;
	const int m = tm.tm_mon + 1;
	const s64 days = 365LL * (y - 1970) + ((y - 1969) / 4) - ((y - 1901) / 100) + ((y - 1601) / 400);
	static constexpr int cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
	const bool leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
	const s64 yday = cum[m - 1] + (tm.tm_mday - 1) + ((leap && m > 2) ? 1 : 0);
	const s64 t = (days + yday) * 86400 + tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec;
	m_rtc_offset = t - host;
}

void RTCEEPROM::Transfer(std::vector<u8>& data)
{
	if (data.empty())
		return;
	const u8 cmd = data[0];
	if ((cmd & 0xF0) == 0xA0)
	{
		const u32 addr = (data.size() > 1) ? (((cmd & 1u) << 8) | data[1]) : 0;
		switch (cmd & 0x0E)
		{
			case 0x8: // read
				for (size_t i = 2; i < data.size(); i++)
					data[i] = eeprom[(addr * 2 + (i - 2)) & (EEPROM_SIZE - 1)];
				break;
			case 0x4: // write
				// One page of 8 words: the firmware sends more slots than that (stale bytes of its buffer).
				if (m_write_enabled)
				{
					for (size_t i = 2; i < data.size() && i < 2 + 16; i++)
					{
						const u32 byte = (addr & ~7u) * 2 + (((addr & 7u) * 2 + (i - 2)) & 15u);
						eeprom[byte & (EEPROM_SIZE - 1)] = data[i];
					}
					eeprom_dirty = true;
				}
				break;
			case 0x2: // 0xA3: write enable
				m_write_enabled = true;
				break;
			case 0x0: // 0xA0: write disable
				m_write_enabled = false;
				break;
			default:
				Log("unknown EEPROM command %02X", cmd);
				break;
		}
		return;
	}

	int reg = cmd >> 4;
	switch (cmd & 0x0F)
	{
		case 0x0:
		case 0x1: // burst write
			// The firmware sends more slots than registers (stale buffer bytes at the end), so the burst
			// stops after register E instead of wrapping to F again.
			for (size_t i = 1; i < data.size() && i <= 16; i++, reg = (reg + 1) & 15)
				WriteRegister(reg, data[i]);
			break;
		case 0x4:
		case 0x5: // burst read
			for (size_t i = 1; i < data.size(); i++, reg = (reg + 1) & 15)
				data[i] = (i <= 16) ? ReadRegister(reg) : 0;
			break;
		case 0x8: // write one
			if (data.size() > 1)
				WriteRegister(reg, data[1]);
			break;
		case 0xC: // read one
			if (data.size() > 1)
				data[1] = ReadRegister(reg);
			break;
		default:
			Log("unknown RTC command %02X", cmd);
			break;
	}
}

void RTCEEPROM::DoState(StateStream& s)
{
	s.Marker(0x52544345); // "RTCE"
	s.Do(m_rtc_regs);
	s.Do(m_rtc_offset);
	s.Do(m_write_enabled);
}
