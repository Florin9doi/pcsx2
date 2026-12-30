// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/printer-page.h"
#include "USB/usb-printer/printer-protocol.h"

#include "StateWrapper.h"

#include "common/Console.h"

#include <algorithm>

// Sony DPP dye sublimation printers ("SONY-Original").
//
// Commands: 1B, the type, 32 bit big endian length, 00, data.
//           1B, CF or EA, 4 bytes of parameters, 32 bit big endian length, 00, data.
//   12, E0, CF  queries, the length is the size of the answer
//   15          setup, with the size of the image
//   EA          a part of the image, RGB
//   EE          copies
//   0A          print
//
// The language monitor of the Windows driver uses other commands, which aren't implemented.

namespace usb_printer
{
	namespace
	{
		enum Command : u8
		{
			CMD_PRINT = 0x0a,
			CMD_GET_INFO = 0x12,
			CMD_SETUP = 0x15,
			CMD_GET_PAGE = 0xcf,
			CMD_GET_STATUS = 0xe0,
			CMD_IMAGE = 0xea,
			CMD_COPIES = 0xee,
		};

		constexpr u32 MAX_REPLY = 256;
		constexpr u32 MAX_PARAMETERS = 64;

		constexpr u32 BE16(const u8* p)
		{
			return (p[0] << 8) | p[1];
		}

		constexpr u8 Hi(u16 value)
		{
			return static_cast<u8>(value >> 8);
		}

		constexpr u8 Lo(u16 value)
		{
			return static_cast<u8>(value);
		}

		class SonyProtocol final : public PrinterProtocol
		{
		public:
			explicit SonyProtocol(const SonyPaper& paper)
				: m_paper(paper)
			{
			}

			void Write(const u8* data, u32 size) override;
			void Reset() override;
			void DoState(StateWrapper& sw) override;

		private:
			void RunHeader();
			void RunCommand();
			void RunQuery();
			void WriteImage(const u8* data, u32 size);
			void EndPage();

			const SonyPaper m_paper;

			std::vector<u8> m_header;
			std::vector<u8> m_data; // the start of it
			u32 m_length = 0;
			u32 m_remaining = 0;

			u32 m_width = 0;
			u32 m_height = 0;
			u32 m_rows = 0;
			bool m_in_page = false; // also when the page can't be saved
			std::vector<u8> m_row;
			PageWriter m_page;
		};
	} // namespace

	void SonyProtocol::EndPage()
	{
		m_page.Close();
		m_row.clear();
		m_rows = 0;
		m_in_page = false;
	}

	void SonyProtocol::Reset()
	{
		PrinterProtocol::Reset();
		m_page.Cancel();
		EndPage();
		m_header.clear();
		m_data.clear();
		m_remaining = 0;
	}

	void SonyProtocol::DoState(StateWrapper& sw)
	{
		PrinterProtocol::DoState(sw);
		sw.Do(&m_header);
		sw.Do(&m_data);
		sw.Do(&m_length);
		sw.Do(&m_remaining);
		sw.Do(&m_width);
		sw.Do(&m_height);
		sw.Do(&m_rows);
		sw.Do(&m_in_page);
		sw.Do(&m_row);

		// The start of the page isn't in the state, so the rest of it isn't saved either.
		if (sw.IsReading())
			m_page.Cancel();
	}

	void SonyProtocol::Write(const u8* data, u32 size)
	{
		while (size > 0)
		{
			if (m_remaining > 0)
			{
				const u32 count = std::min(size, m_remaining);
				if (m_header[1] == CMD_IMAGE)
					WriteImage(data, count);
				else if (m_data.size() < MAX_PARAMETERS)
					m_data.insert(m_data.end(), data, data + std::min<size_t>(count, MAX_PARAMETERS - m_data.size()));

				data += count;
				size -= count;
				m_remaining -= count;
				if (m_remaining == 0)
					RunCommand();
				continue;
			}

			const u8 value = *data++;
			size--;
			if (m_header.empty() && value != 0x1b)
				continue;

			m_header.push_back(value);
			const size_t header_size = (m_header.size() >= 2 && (m_header[1] == CMD_GET_PAGE || m_header[1] == CMD_IMAGE)) ? 11 : 7;
			if (m_header.size() == header_size)
				RunHeader();
		}
	}

	void SonyProtocol::RunHeader()
	{
		const u8* length = &m_header[m_header.size() - 5];
		m_length = (BE16(length) << 16) | BE16(length + 2);
		m_data.clear();

		switch (m_header[1])
		{
			case CMD_GET_INFO:
			case CMD_GET_STATUS:
			case CMD_GET_PAGE:
				RunQuery();
				m_header.clear();
				break;

			default:
				m_remaining = m_length;
				if (m_remaining == 0)
					RunCommand();
				break;
		}
	}

	void SonyProtocol::RunCommand()
	{
		switch (m_header[1])
		{
			case CMD_SETUP:
				if (m_data.size() >= 13)
				{
					// A page which is still open was cancelled.
					m_page.Cancel();
					EndPage();
					m_width = BE16(&m_data[9]);
					m_height = BE16(&m_data[11]);
					DevCon.WriteLn("Printer: Image of %ux%u", m_width, m_height);
				}
				break;

			case CMD_COPIES:
				if (m_data.size() >= 2)
					DevCon.WriteLn("Printer: %u copies", BE16(m_data.data()));
				break;

			case CMD_PRINT:
				if (m_in_page)
					EndPage();
				break;

			case CMD_IMAGE:
				break;

			default:
				DevCon.WriteLn("Printer: Command %02X with %u bytes", m_header[1], m_length);
				break;
		}
		m_header.clear();
	}

	void SonyProtocol::WriteImage(const u8* data, u32 size)
	{
		if (m_width == 0 || m_height == 0)
			return;

		const size_t row_size = static_cast<size_t>(m_width) * 3;
		while (size > 0)
		{
			if (!m_in_page)
			{
				m_in_page = true;
				m_page.Open(m_width, m_paper.dpi, m_paper.dpi);
			}

			const u32 count = static_cast<u32>(std::min<size_t>(size, row_size - m_row.size()));
			m_row.insert(m_row.end(), data, data + count);
			data += count;
			size -= count;
			if (m_row.size() < row_size)
				break;

			m_page.Row(m_row.data());
			m_row.clear();
			if (++m_rows == m_height)
				EndPage();
		}
	}

	void SonyProtocol::RunQuery()
	{
		const SonyPaper& p = m_paper;
		std::vector<u8> reply;

		switch (m_header[1])
		{
			case CMD_GET_INFO:
				reply = {0x02, 0xc0, 0x00, 0x15, Hi(p.max_width), Lo(p.max_width), Hi(p.max_height), Lo(p.max_height),
					Hi(p.max_width), Lo(p.max_width), Hi(p.max_height), Lo(p.max_height), Hi(p.dpi), Lo(p.dpi), 0x00, 0x00,
					0x15, 0x01, 0x03, '#', '0', '1', '.', '0', '0'};
				break;

			case CMD_GET_STATUS: // 40 is ready
				reply = {0x0d, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00, 0x01, 0x24, 0x38,
					Hi(p.max_width), Lo(p.max_width), Hi(p.max_height), Lo(p.max_height)};
				break;

			case CMD_GET_PAGE:
			{
				const u8 page = m_header[4];
				const u8 length = static_cast<u8>(m_length - 4);
				switch (page)
				{
					case 2:
						reply = {0x00, 0x00, 0x00, length, page, 0x00, 0x40, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
							0x00, 0x00, 0x0e, 0x00, 0x00, 0x07};
						break;
					case 3:
						reply = {0x00, 0x00, 0x00, length, page, 0x00, 0x20, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
							0x00, 0x00, 0x07, 0x00, 0x00, 0x04};
						break;
					case 4: // paper
						reply = {0x00, 0x00, 0x00, length, page, 0x00, 0x00, 0x18, p.size_code, p.type_code, 0x01, 0x00, 0x02, 0x00};
						break;
					case 5: // size of the paper
						reply = {0x00, 0x00, 0x00, length, page, 0x00, Hi(p.height), Lo(p.height), Hi(p.width), Lo(p.width)};
						break;
					default:
						reply = {0x00, 0x00, 0x00, length, page};
						break;
				}
				break;
			}

			default:
				break;
		}

		DevCon.WriteLn("Printer: Query %02X %02X, %u bytes", m_header[1], m_header[4], m_length);
		reply.resize(std::min(m_length, MAX_REPLY));

		// The answers which weren't read belong to an earlier query.
		ClearReplies();
		if (!reply.empty())
			Reply(reply.data(), reply.size());
	}

	std::unique_ptr<PrinterProtocol> CreateSonyProtocol(const SonyPaper& paper)
	{
		return std::make_unique<SonyProtocol>(paper);
	}
} // namespace usb_printer
