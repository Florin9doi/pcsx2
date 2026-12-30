// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/printer-page.h"
#include "USB/usb-printer/printer-protocol.h"

#include "StateWrapper.h"

#include <algorithm>
#include <array>

// Canon BJL and BJ raster, spoken by the Sony MPR printers (made by Canon).
//
// Commands: ESC ( c or ESC [ c, 16 bit little endian length, data. The values in the data are big endian.
//   ESC [ K  mode (16 bit), 1F: lines of text between BJLSTART and BJLEND, 1E: status request, e.g. SSR=DWS,DOC;
//   ESC ( b  compression
//   ESC ( d  resolution
//   ESC ( p  page size
//   ESC ( t  bits per color
//   ESC ( L  order of the colors, e.g. KYMC
//   ESC ( J  rows per block
//   ESC ( F  one color of a block, PackBits, each row ends with 80
//   ESC ( A  one color of a row, the letter of the color and PackBits
//   ESC ( e  move down
//   FF       end of the page

namespace usb_printer
{
	namespace
	{
		constexpr u32 PNG_DPI = 200;

		// Measured with the picture in the game: Motion Gravure Series, plain paper. The drops cover more of the smaller
		// pixels of 600 dpi (MPR-505) than of 360 dpi (MPR-G600).
		constexpr float DOT_GAIN_360DPI = 3.0f;
		constexpr float DOT_GAIN_600DPI = 4.25f;

		// A 2 bit value is the number of drops, one covers most of the pixel.
		constexpr u16 LEVELS_1BIT[4] = {0, 256, 0, 0};
		constexpr u16 LEVELS_2BIT[4] = {0, 205, 256, 256};
		constexpr Ink INKS[4] = {{{256, 0, 0, 0}}, {{0, 256, 0, 0}}, {{0, 0, 256, 0}}, {{0, 0, 0, 256}}};

		constexpr u32 BE16(const u8* p)
		{
			return (p[0] << 8) | p[1];
		}

		constexpr u32 BE32(const u8* p)
		{
			return (BE16(p) << 16) | BE16(p + 2);
		}

		class CanonProtocol final : public PrinterProtocol
		{
		public:
			void Write(const u8* data, u32 size) override;
			void Reset() override;
			void DoState(StateWrapper& sw) override;

		protected:
			bool GetIdleStatus(std::vector<u8>& status) override;

		private:
			enum class State : u8
			{
				Text,
				Escape,
				Command,
				LengthLow,
				LengthHigh,
				Data,
			};

			void ResetPage();
			void RunCommand();
			void RunBJL();
			void DrawBlock();
			void DrawRow();
			void DrawColor(char color, u32 y, const std::vector<u8>& row);
			void MoveDown(u32 count);
			bool BeginPage();
			void EndPage();

			State m_state = State::Text;
			u8 m_group = 0; // ( or [
			u8 m_command = 0;
			u16 m_length = 0;
			std::vector<u8> m_data;

			u32 m_dpi_x = 600;
			u32 m_dpi_y = 600;
			u32 m_page_width = 0; // dots
			u32 m_page_height = 0;
			std::array<u8, 4> m_bits = {1, 1, 1, 1}; // C, M, Y, K
			std::string m_order = "KYMC";
			u32 m_block_rows = 16;
			bool m_compressed = true;
			u32 m_color = 0; // index in m_order
			u32 m_y = 0;
			bool m_in_page = false; // also when the page can't be saved
			InkPage m_page;
		};
	} // namespace

	void CanonProtocol::ResetPage()
	{
		m_color = 0;
		m_y = 0;
		m_in_page = false;
	}

	void CanonProtocol::Reset()
	{
		PrinterProtocol::Reset();
		m_state = State::Text;
		m_data.clear();
		m_page.Cancel();
		ResetPage();
	}

	void CanonProtocol::DoState(StateWrapper& sw)
	{
		PrinterProtocol::DoState(sw);
		sw.Do(&m_state);
		sw.Do(&m_group);
		sw.Do(&m_command);
		sw.Do(&m_length);
		sw.Do(&m_data);
		sw.Do(&m_dpi_x);
		sw.Do(&m_dpi_y);
		sw.Do(&m_page_width);
		sw.Do(&m_page_height);
		sw.Do(&m_bits);
		sw.Do(&m_order);
		sw.Do(&m_block_rows);
		sw.Do(&m_compressed);
		sw.Do(&m_color);
		sw.Do(&m_y);
		sw.Do(&m_in_page);

		// The start of the page isn't in the state, so the rest of it isn't saved either.
		if (sw.IsReading())
			m_page.Cancel();
	}

	bool CanonProtocol::GetIdleStatus(std::vector<u8>& status)
	{
		// Ready.
		status = {0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0xff};
		return true;
	}

	void CanonProtocol::Write(const u8* data, u32 size)
	{
		for (u32 i = 0; i < size; i++)
		{
			const u8 value = data[i];
			switch (m_state)
			{
				case State::Text:
					if (value == 0x1b)
						m_state = State::Escape;
					else if (value == 0x0c)
						EndPage();
					break;

				case State::Escape:
					m_group = value;
					m_state = (value == '(' || value == '[') ? State::Command : State::Text;
					break;

				case State::Command:
					m_command = value;
					m_state = State::LengthLow;
					break;

				case State::LengthLow:
					m_length = value;
					m_state = State::LengthHigh;
					break;

				case State::LengthHigh:
					m_length |= value << 8;
					m_data.clear();
					m_state = State::Data;
					if (m_length == 0)
						RunCommand();
					break;

				case State::Data:
				{
					const u32 count = std::min<u32>(size - i, m_length - static_cast<u32>(m_data.size()));
					m_data.insert(m_data.end(), data + i, data + i + count);
					i += count - 1;
					if (m_data.size() == m_length)
						RunCommand();
					break;
				}
			}
		}
	}

	void CanonProtocol::RunBJL()
	{
		if (m_data.size() < 2)
			return;

		const std::string_view text(reinterpret_cast<const char*>(m_data.data()) + 2, m_data.size() - 2);
		if (m_data[1] == 0x1e)
		{
			// 16 bit length with itself, then the values. NO is no error, 4,00 is ready.
			const size_t start = text.find("SSR=");
			if (start == std::string_view::npos)
				return;

			std::string reply(2, '\0');
			std::string_view keys = text.substr(start + 4);
			keys = keys.substr(0, keys.find(';'));
			while (keys.size() >= 3)
			{
				reply += keys.substr(0, 3);
				reply += keys.starts_with("DOC") ? ":4,00,NO;" : ":NO;";
				keys = keys.substr(std::min<size_t>(4, keys.size()));
			}
			reply[0] = static_cast<char>(reply.size() >> 8);
			reply[1] = static_cast<char>(reply.size());

			ClearReplies();
			Reply(reply);
			return;
		}

		// A new job, the last one was cancelled if its page is still open.
		if (text.find("ControlMode=") != std::string_view::npos)
			EndPage();
	}

	void CanonProtocol::RunCommand()
	{
		m_state = State::Text;

		const u8* data = m_data.data();
		const size_t size = m_data.size();

		if (m_group == '[')
		{
			if (m_command == 'K')
				RunBJL();
			return;
		}

		switch (m_command)
		{
			case 'd':
				if (size >= 4 && BE16(data) != 0 && BE16(data + 2) != 0)
				{
					m_dpi_x = BE16(data);
					m_dpi_y = BE16(data + 2);
				}
				else if (size >= 2 && BE16(data) != 0)
				{
					m_dpi_x = m_dpi_y = BE16(data);
				}
				break;

			case 'p':
				if (size >= 0x1e)
				{
					if (const u32 unit = BE16(data + 0x0c); unit != 0)
					{
						m_page_width = static_cast<u32>(static_cast<u64>(BE32(data + 0x16)) * m_dpi_x / unit);
						m_page_height = static_cast<u32>(static_cast<u64>(BE32(data + 0x1a)) * m_dpi_y / unit);
					}
				}
				else if (size >= 6) // 1/60 inch
				{
					m_page_height = BE16(data) * m_dpi_y / 60;
					m_page_width = BE16(data + 4) * m_dpi_x / 60;
				}
				break;

			case 'b':
				if (size >= 1)
					m_compressed = (data[0] != 0);
				break;

			case 't':
				if (size >= 15 && data[0] == 0x80)
				{
					for (u32 i = 0; i < 4; i++)
						m_bits[i] = (data[3 + 3 * i] == 2) ? 2 : 1;
				}
				else if (size >= 1 && (data[0] == 1 || data[0] == 2))
				{
					m_bits.fill(data[0]);
				}
				break;

			case 'L':
				m_order.assign(reinterpret_cast<const char*>(data), size);
				m_color = 0;
				break;

			case 'J':
				if (size >= 1 && data[0] != 0)
					m_block_rows = data[0];
				break;

			case 'e':
				if (size >= 2)
					MoveDown(BE16(data));
				break;

			case 'F':
				DrawBlock();
				break;

			case 'A':
				DrawRow();
				break;

			default:
				break;
		}
	}

	bool CanonProtocol::BeginPage()
	{
		if (!m_in_page)
		{
			m_in_page = true;
			m_page.Begin((m_page_width != 0) ? m_page_width : (m_dpi_x * 8), m_page_height, m_dpi_x, m_dpi_y, PNG_DPI,
				(m_dpi_x > 360) ? DOT_GAIN_600DPI : DOT_GAIN_360DPI);
		}
		return m_page.IsOpen();
	}

	void CanonProtocol::EndPage()
	{
		m_page.End();
		ResetPage();
	}

	void CanonProtocol::MoveDown(u32 count)
	{
		// Before the page this is only a part of the setup.
		if (count == 0)
			return;

		BeginPage();
		m_y += count;
		m_page.FinishRows(static_cast<s32>(m_y));
	}

	// Unpacks a row. Returns the position after it.
	static size_t UnpackRow(const std::vector<u8>& data, size_t pos, std::vector<u8>& row)
	{
		row.clear();
		while (pos < data.size())
		{
			const u8 code = data[pos++];
			if (code == 0x80)
				break;

			if (code > 0x80)
			{
				if (pos < data.size())
					row.insert(row.end(), 257 - code, data[pos++]);
			}
			else
			{
				const size_t count = std::min<size_t>(code + 1, data.size() - pos);
				row.insert(row.end(), data.begin() + pos, data.begin() + pos + count);
				pos += count;
			}
		}
		return pos;
	}

	void CanonProtocol::DrawColor(char color, u32 y, const std::vector<u8>& row)
	{
		static constexpr std::string_view COLORS = "CMYK";
		const size_t index = COLORS.find(color);
		if (index == std::string_view::npos)
			return;

		m_page.Draw(0, static_cast<s32>(y), row.data(), static_cast<u32>(row.size()), m_bits[index], INKS[index],
			(m_bits[index] == 2) ? LEVELS_2BIT : LEVELS_1BIT);
	}

	void CanonProtocol::DrawBlock()
	{
		if (BeginPage() && m_color < m_order.size())
		{
			std::vector<u8> row;
			size_t pos = 0;
			for (u32 y = 0; y < m_block_rows && pos < m_data.size(); y++)
			{
				pos = UnpackRow(m_data, pos, row);
				DrawColor(m_order[m_color], m_y + y, row);
			}
		}

		if (++m_color >= m_order.size())
		{
			m_color = 0;
			MoveDown(m_block_rows);
		}
	}

	void CanonProtocol::DrawRow()
	{
		if (m_data.empty() || !BeginPage())
			return;

		std::vector<u8> row;
		if (m_compressed)
			UnpackRow(m_data, 1, row);
		else
			row.assign(m_data.begin() + 1, m_data.end());
		DrawColor(static_cast<char>(m_data[0]), m_y, row);
	}

	std::unique_ptr<PrinterProtocol> CreateCanonProtocol()
	{
		return std::make_unique<CanonProtocol>();
	}
} // namespace usb_printer
