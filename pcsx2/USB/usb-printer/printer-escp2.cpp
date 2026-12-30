// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/printer-escp2.h"

#include "StateWrapper.h"

#include "common/Console.h"

#include <algorithm>
#include <cstring>

namespace usb_printer
{
	static constexpr size_t MAX_COMMAND = 4 * 1024 * 1024;

	// Measured with the pictures in the games: Colorio Hagaki Print (PM-880C) and Gran Turismo 4 (the others).
	static constexpr float DOT_GAIN_SIX_COLORS = 4.0f;
	static constexpr float DOT_GAIN = 1.5f;

	static constexpr u16 LEVELS_1BIT[4] = {0, 256, 0, 0};
	static constexpr u16 LEVELS_2BIT[4] = {0, 85, 171, 256}; // size of the dot

	static constexpr s32 LE16(const u8* p)
	{
		return p[0] | (p[1] << 8);
	}

	static constexpr s32 LE32(const u8* p)
	{
		return static_cast<s32>(static_cast<u32>(LE16(p)) | (static_cast<u32>(LE16(p + 2)) << 16));
	}

	// The parameters come with 16 or 32 bits.
	static constexpr s32 GetValue(const u8* p, u32 size)
	{
		return (size >= 4) ? LE32(p) : ((size >= 2) ? static_cast<s16>(LE16(p)) : 0);
	}

	static constexpr Ink GetInk(u8 color)
	{
		switch (color)
		{
			case 0x01: // magenta
				return {{0, 256, 0, 0}};
			case 0x02: // cyan
				return {{256, 0, 0, 0}};
			case 0x04: // yellow
				return {{0, 0, 256, 0}};
			case 0x07: // red
				return {{0, 239, 256, 0}};
			case 0x08: // blue
				return {{256, 239, 0, 0}};
			case 0x10: // light black
			case 0x40:
				return {{0, 0, 0, 102}};
			case 0x11: // light magenta
				return {{0, 90, 0, 0}};
			case 0x12: // light cyan
				return {{90, 0, 0, 0}};
			case 0x14: // dark yellow
				return {{0, 34, 256, 0}};
			case 0x00: // black
			default:
				return {{0, 0, 0, 256}};
		}
	}

	// The inks of the PictureMate, fitted to the color table (RGB to ink) of the printer driver in Gran Turismo 4 and
	// to the page of the C86. The blue ink is a violet: the driver also uses it for dark red and orange, which come
	// out green with cyan and magenta in equal parts. Only tested with one photo, needs proper testing.
	static constexpr Ink GetRedBlueInk(u8 color)
	{
		switch (color)
		{
			case 0x01: // magenta
				return {{0, 217, 60, 0}};
			case 0x02: // cyan
				return {{338, 62, 1, 0}};
			case 0x04: // yellow
				return {{9, 10, 515, 0}};
			case 0x07: // red
				return {{44, 200, 140, 0}};
			case 0x08: // blue
				return {{112, 334, 48, 0}};
			case 0x00: // black
			default:
				return {{0, 0, 0, 192}};
		}
	}

	// Returns the size of the compressed data, 0 if it isn't complete.
	static size_t UnpackBits(const u8* in, size_t size, std::vector<u8>& out, size_t out_size)
	{
		out.clear();
		size_t pos = 0;
		while (out.size() < out_size)
		{
			if (pos + 1 >= size)
				return 0;

			const u8 code = in[pos++];
			if (code < 0x80)
			{
				const size_t count = code + 1;
				if (pos + count > size)
					return 0;
				out.insert(out.end(), in + pos, in + pos + count);
				pos += count;
			}
			else
			{
				out.insert(out.end(), 257 - code, in[pos++]);
			}
		}
		out.resize(out_size);
		return pos;
	}

	EscP2::EscP2(EpsonHead head, u32 png_dpi)
		: m_head(head)
		, m_png_dpi(png_dpi)
	{
	}

	void EscP2::ResetSettings()
	{
		m_page_units = m_vertical_units = m_horizontal_units = 360;
		m_dpi_x = m_nozzle_dpi = 360;
		m_paper_width = m_paper_height = 0;
		m_top = m_bottom = 0;
		m_x = m_y = 0;
		m_color = 0;
		m_microweave = false;
	}

	void EscP2::Reset()
	{
		m_page.Cancel();
		m_in_page = false;
		m_buffer.clear();
		m_pos = 0;
		m_remote = false;
		m_status_enabled = false;
		ResetSettings();
	}

	void EscP2::DoState(StateWrapper& sw)
	{
		u32 pos = static_cast<u32>(m_pos);
		sw.Do(&m_buffer);
		sw.Do(&pos);
		m_pos = pos;
		sw.Do(&m_remote);
		sw.Do(&m_status_enabled);
		sw.Do(&m_page_units);
		sw.Do(&m_vertical_units);
		sw.Do(&m_horizontal_units);
		sw.Do(&m_dpi_x);
		sw.Do(&m_nozzle_dpi);
		sw.Do(&m_paper_width);
		sw.Do(&m_paper_height);
		sw.Do(&m_top);
		sw.Do(&m_bottom);
		sw.Do(&m_x);
		sw.Do(&m_y);
		sw.Do(&m_color);
		sw.Do(&m_microweave);
		sw.Do(&m_in_page);
		sw.Do(&m_above);

		// The start of the page isn't in the state, so the rest of it isn't saved either.
		if (sw.IsReading())
			m_page.Cancel();
	}

	void EscP2::Write(const u8* data, size_t size)
	{
		m_buffer.insert(m_buffer.end(), data, data + size);
		while (m_pos < m_buffer.size())
		{
			const u8* p = &m_buffer[m_pos];
			const size_t available = m_buffer.size() - m_pos;
			size_t used = m_remote ? RunRemote(p, available) : Run(p, available);
			if (used == 0)
			{
				if (available < MAX_COMMAND)
					break;
				used = 1; // no command is that long
			}
			m_pos += used;
		}

		if (m_pos == m_buffer.size())
		{
			m_buffer.clear();
			m_pos = 0;
		}
		else if (m_pos > 0x10000)
		{
			m_buffer.erase(m_buffer.begin(), m_buffer.begin() + m_pos);
			m_pos = 0;
		}
	}

	void EscP2::End()
	{
		EndPage();
		m_buffer.clear();
		m_pos = 0;
		m_remote = false;
	}

	void EscP2::EndPage()
	{
		if (m_in_page)
			m_page.End();
		m_in_page = false;
		m_x = 0;
		m_y = 0;
	}

	// Two letters, 16 bit length, data. Until ESC 00 00 00.
	size_t EscP2::RunRemote(const u8* p, size_t size)
	{
		if (size < 4)
			return 0;

		if (p[0] == 0x1b)
		{
			m_remote = false;
			return (p[1] == 0) ? 4 : Run(p, size);
		}

		const size_t length = 4 + LE16(p + 2);
		if (size < length)
			return 0;
		if (p[0] == 'S' && p[1] == 'T' && length >= 6)
			m_status_enabled = (p[5] != 0);
		return length;
	}

	size_t EscP2::Run(const u8* p, size_t size)
	{
		if (p[0] != 0x1b)
		{
			if (p[0] == '\r')
				m_x = 0;
			else if (p[0] == '\f')
				EndPage();
			return 1;
		}
		if (size < 2)
			return 0;

		switch (p[1])
		{
			case 0x01: // ESC 01 @EJL ... LF, any number of lines
			{
				size_t pos = 2;
				while (pos < size && p[pos] == '@')
				{
					const void* end = std::memchr(p + pos, '\n', size - pos);
					if (!end)
						return 0;
					pos = static_cast<const u8*>(end) - p + 1;
				}
				return (pos < size) ? pos : 0;
			}

			case '@':
				// Another page without a form feed.
				EndPage();
				ResetSettings();
				return 2;

			case '(':
			{
				if (size < 5)
					return 0;
				const u32 length = LE16(p + 3);
				if (size < 5 + length)
					return 0;
				if (p[2] == 'R' && length >= 8 && std::memcmp(p + 6, "REMOTE1", 7) == 0)
					m_remote = true;
				else
					RunExtended(p[2], p + 5, length);
				return 5 + length;
			}

			case 'i':
				return (size >= 9) ? RunRaster(p, size) : 0;

			case '.':
				return (size >= 8) ? RunOldRaster(p, size) : 0;

			case '\\':
				if (size < 4)
					return 0;
				m_x += static_cast<s16>(LE16(p + 2));
				return 4;

			case '$':
				if (size < 4)
					return 0;
				m_x = LE16(p + 2);
				return 4;

			case 'r':
				if (size < 3)
					return 0;
				m_color = p[2];
				return 3;

			case 'J': // 1/180 inch
				if (size < 3)
					return 0;
				m_y += p[2] * m_vertical_units / 180;
				return 3;

			// Text settings with a parameter.
			case 'U':
			case 0x19:
			case '+':
			case 'x':
			case 'k':
			case 'C':
			case 't':
			case 'l':
			case 'Q':
				return (size >= 3) ? 3 : 0;

			case 0x00:
				return (size >= 4) ? 4 : 0;

			default:
				return 2;
		}
	}

	void EscP2::RunExtended(u8 command, const u8* p, u32 size)
	{
		switch (command)
		{
			case 'U': // units
				if (size >= 5 && p[0] != 0 && p[1] != 0 && p[2] != 0)
				{
					const s32 base = LE16(p + 3);
					m_page_units = std::max(base / p[0], 1);
					m_vertical_units = std::max(base / p[1], 1);
					m_horizontal_units = std::max(base / p[2], 1);
				}
				else if (size >= 1 && p[0] != 0)
				{
					m_page_units = m_vertical_units = m_horizontal_units = 3600 / p[0];
				}
				break;

			case 'D': // distance of the nozzles and the dots
				if (size >= 4 && p[2] != 0 && p[3] != 0)
				{
					m_nozzle_dpi = std::max(LE16(p) / p[2], 1);
					m_dpi_x = std::max(LE16(p) / p[3], 1);
				}
				break;

			case 'S': // paper size
				if (size >= 8)
				{
					m_paper_width = std::max(LE32(p), 0);
					m_paper_height = std::max(LE32(p + 4), 0);
				}
				break;

			case 'C': // page length
				if (m_paper_height == 0)
					m_paper_height = std::max(GetValue(p, size), 0);
				break;

			case 'c': // margins
				if (size >= 8)
				{
					m_top = LE32(p);
					m_bottom = LE32(p + 4);
				}
				else if (size >= 4)
				{
					m_top = static_cast<s16>(LE16(p));
					m_bottom = LE16(p + 2);
				}
				break;

			case 'V':
				m_y = GetValue(p, size);
				break;

			case 'v':
				m_y += GetValue(p, size);
				break;

			case '/':
				m_x += GetValue(p, size);
				break;

			case '$':
				m_x = GetValue(p, size);
				break;

			case 'i':
				m_microweave = (size >= 1 && p[0] != 0);
				break;

			default:
				break;
		}
	}

	s32 EscP2::GetHeadY() const
	{
		return m_y + static_cast<s32>(static_cast<s64>(m_top) * m_vertical_units / m_page_units);
	}

	s32 EscP2::GetHeadX() const
	{
		return static_cast<s32>(static_cast<s64>(m_x) * m_dpi_x / m_horizontal_units);
	}

	// ESC i: color, compression, bits, bytes per row (16 bit), rows (16 bit), data.
	size_t EscP2::RunRaster(const u8* p, size_t size)
	{
		const u32 bits = p[4];
		const u32 row_size = LE16(p + 5);
		const u32 rows = LE16(p + 7);
		const size_t dots_size = static_cast<size_t>(row_size) * rows;

		size_t used = dots_size;
		if (p[3] != 0)
		{
			used = UnpackBits(p + 9, size - 9, m_dots, dots_size);
			if (used == 0 && dots_size > 0)
				return 0;
		}
		else
		{
			if (size - 9 < dots_size)
				return 0;
			m_dots.assign(p + 9, p + 9 + dots_size);
		}

		if (bits == 1 || bits == 2)
			Draw(p[2], bits, row_size, rows, m_microweave ? 1 : std::max(m_vertical_units / m_nozzle_dpi, 1));
		return 9 + used;
	}

	// ESC .: compression, vertical and horizontal distance (1/3600 inch), rows, dots per row (16 bit), data.
	size_t EscP2::RunOldRaster(const u8* p, size_t size)
	{
		const u32 rows = p[5];
		const u32 width = LE16(p + 6);
		const u32 row_size = (width + 7) / 8;
		const size_t dots_size = static_cast<size_t>(row_size) * rows;

		size_t used = dots_size;
		if (p[2] != 0)
		{
			used = UnpackBits(p + 8, size - 8, m_dots, dots_size);
			if (used == 0 && dots_size > 0)
				return 0;
		}
		else
		{
			if (size - 8 < dots_size)
				return 0;
			m_dots.assign(p + 8, p + 8 + dots_size);
		}

		if (p[4] != 0)
			m_dpi_x = 3600 / p[4];
		Draw(m_color, 1, row_size, rows, std::max(m_vertical_units * p[3] / 3600, 1));
		m_x += static_cast<s32>(static_cast<s64>(width) * m_horizontal_units / m_dpi_x);
		return 8 + used;
	}

	void EscP2::Draw(u8 color, u32 bits, u32 row_size, u32 rows, s32 row_distance)
	{
		const auto first = std::find_if(m_dots.begin(), m_dots.end(), [](u8 value) { return value != 0; });
		if (first == m_dots.end())
			return;

		// The nozzles of the C86 for yellow, magenta and cyan are below each other. The position is the one of yellow,
		// black is next to cyan.
		s32 nozzle = 0;
		if (m_head == EpsonHead::StackedColors)
			nozzle = (color == 0x04) ? 0 : ((color == 0x01) ? 60 : 120);

		const s32 head_y = GetHeadY();
		const s32 head_x = GetHeadX();
		const s32 y = head_y + nozzle * row_distance;

		if (!m_in_page)
		{
			s32 width = (m_paper_width != 0) ? static_cast<s32>(static_cast<s64>(m_paper_width) * m_dpi_x / m_page_units) : (m_dpi_x * 17 / 2);
			s32 height = m_paper_height;
			m_above = 0;

			// Without margins the image is larger than the paper. Keep all of it.
			if (m_paper_height != 0 && m_bottom > m_paper_height)
			{
				const s32 first_y = y + static_cast<s32>((first - m_dots.begin()) / row_size) * row_distance;
				m_above = std::max(-first_y, 0);
				width += m_dpi_x / 4;
				height = m_bottom;
			}

			height = static_cast<s32>(static_cast<s64>(height) * m_vertical_units / m_page_units);
			if (height != 0)
				height += m_above;

			m_in_page = true;
			m_page.Begin(width, height, m_dpi_x, m_vertical_units, m_png_dpi,
				(m_head == EpsonHead::SixColors) ? DOT_GAIN_SIX_COLORS : DOT_GAIN);
		}

		// The paper only moves forward.
		m_page.FinishRows(head_y + m_above);

		const Ink ink = (m_head == EpsonHead::RedBlue) ? GetRedBlueInk(color) : GetInk(color);
		for (u32 i = 0; i < rows; i++)
		{
			m_page.Draw(head_x, y + m_above + static_cast<s32>(i) * row_distance, &m_dots[static_cast<size_t>(i) * row_size],
				row_size, bits, ink, (bits == 2) ? LEVELS_2BIT : LEVELS_1BIT);
		}
	}
} // namespace usb_printer
