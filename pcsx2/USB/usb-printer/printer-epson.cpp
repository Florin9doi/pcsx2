// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/printer-escp2.h"
#include "USB/usb-printer/printer-protocol.h"

#include "StateWrapper.h"

#include "common/Console.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <algorithm>
#include <cstring>

// Epson printers. The host sends ESC/P2, either as it is or in packets of IEEE 1284.4 ("D4").
//
// Packets: socket of the printer, socket of the host, 16 bit big endian length with the header, credit, control, data.
//   Socket 00  commands which open and close the channels
//   Socket 02  EPSON-CTRL, status
//   Socket 40  EPSON-DATA, ESC/P2
// Credit is the number of packets the other side can send on a channel.

namespace usb_printer
{
	namespace
	{
		// Switches to packets. It is a packet itself, with the command 45. The rest of its 27 bytes depends on the host.
		constexpr u8 ENTER_D4[] = {0x00, 0x00, 0x00, 0x1b, 0x01, '@', 'E', 'J', 'L', ' ', '1', '2', '8', '4', '.', '4', '\n'};
		constexpr size_t ENTER_D4_SIZE = 27;
		// The same with this end leaves the packet mode, there is no answer to it.
		constexpr std::string_view EXIT_D4_END = "@EJL     \n";

		// The start of the first packet, also accepted without the above.
		constexpr u8 D4_INIT[] = {0x00, 0x00, 0x00, 0x08, 0x01, 0x00, 0x00};

		constexpr u32 HEADER_SIZE = 6;

		enum Command : u8
		{
			CMD_INIT = 0x00,
			CMD_OPEN_CHANNEL = 0x01,
			CMD_CLOSE_CHANNEL = 0x02,
			CMD_CREDIT = 0x03,
			CMD_CREDIT_REQUEST = 0x04,
			CMD_EXIT = 0x08,
			CMD_GET_SOCKET_ID = 0x09,
			CMD_GET_SERVICE_NAME = 0x0a,
			CMD_ENTER = 0x45,
			CMD_ERROR = 0x7f,
			CMD_REPLY = 0x80,
		};

		enum Socket : u8
		{
			SOCKET_COMMAND = 0x00,
			SOCKET_CTRL = 0x02,
			SOCKET_DATA = 0x40,
		};

		struct Service
		{
			std::string_view name;
			u8 socket;
		};
		constexpr Service SERVICES[] = {{"EPSON-CTRL", SOCKET_CTRL}, {"EPSON-DATA", SOCKET_DATA}};

		constexpr u32 BE16(const u8* p)
		{
			return (p[0] << 8) | p[1];
		}

		class EpsonProtocol final : public PrinterProtocol
		{
		public:
			EpsonProtocol(EpsonHead head, std::string device_id, u32 png_dpi)
				: m_head(head)
				, m_device_id(std::move(device_id))
				, m_escp2(head, png_dpi)
			{
			}

			void Write(const u8* data, u32 size) override;
			void Reset() override;
			void DoState(StateWrapper& sw) override;

		private:
			// These return false if more data is needed.
			bool RunPlain();
			bool RunPacket();

			void RunCommand(const u8* data, u32 size);
			void RunControl(const u8* data, u32 size);
			void SendPacket(u8 socket, u8 credit, std::string_view data);
			void SendControlReplies();
			bool GetIdleStatus(std::vector<u8>& status) override;
			std::string GetStatus() const;
			std::string GetBinaryStatus() const;
			void Discard(size_t size) { m_buffer.erase(m_buffer.begin(), m_buffer.begin() + size); }

			const EpsonHead m_head;
			const std::string m_device_id;

			std::vector<u8> m_buffer;
			bool m_packets = false;
			u32 m_control_credit = 0;
			std::deque<std::string> m_control_replies;
			EscP2 m_escp2;
		};
	} // namespace

	void EpsonProtocol::Reset()
	{
		PrinterProtocol::Reset();
		m_buffer.clear();
		m_packets = false;
		m_control_credit = 0;
		m_control_replies.clear();
		m_escp2.Reset();
	}

	void EpsonProtocol::DoState(StateWrapper& sw)
	{
		PrinterProtocol::DoState(sw);
		sw.Do(&m_buffer);
		sw.Do(&m_packets);
		sw.Do(&m_control_credit);
		sw.Do(&m_control_replies);
		m_escp2.DoState(sw);
	}

	void EpsonProtocol::Write(const u8* data, u32 size)
	{
		m_buffer.insert(m_buffer.end(), data, data + size);
		while (!m_buffer.empty() && (m_packets ? RunPacket() : RunPlain()))
			;
	}

	bool EpsonProtocol::RunPlain()
	{
		// The buffer starts with (a part of) one of these.
		const auto matches = [this](size_t pos, const u8* pattern, size_t size) {
			return std::memcmp(&m_buffer[pos], pattern, std::min(size, m_buffer.size() - pos)) == 0;
		};

		if (matches(0, D4_INIT, sizeof(D4_INIT)))
		{
			if (m_buffer.size() < sizeof(D4_INIT))
				return false;
			m_packets = true;
			return true;
		}

		if (matches(0, ENTER_D4, sizeof(ENTER_D4)))
		{
			if (m_buffer.size() < ENTER_D4_SIZE)
				return false;
			const bool exit = std::memcmp(&m_buffer[sizeof(ENTER_D4)], EXIT_D4_END.data(), EXIT_D4_END.size()) == 0;
			Discard(ENTER_D4_SIZE);
			if (exit)
				return true;
			DevCon.WriteLn("Printer: IEEE 1284.4 requested");
			SendPacket(SOCKET_COMMAND, 1, std::string_view("\xc5\x00", 2));
			return true;
		}

		size_t pos = 1;
		while (pos < m_buffer.size() && !matches(pos, ENTER_D4, sizeof(ENTER_D4)))
			pos++;
		m_escp2.Write(m_buffer.data(), pos);
		Discard(pos);
		return true;
	}

	bool EpsonProtocol::RunPacket()
	{
		if (m_buffer.size() < HEADER_SIZE)
			return false;

		const u32 length = BE16(&m_buffer[2]);
		if (length < HEADER_SIZE)
		{
			Console.Warning("Printer: Invalid IEEE 1284.4 packet");
			m_packets = false;
			return true;
		}
		if (m_buffer.size() < length)
			return false;

		const std::vector<u8> packet(m_buffer.begin(), m_buffer.begin() + length);
		Discard(length);

		const u8* data = packet.data() + HEADER_SIZE;
		const u32 size = length - HEADER_SIZE;
		switch (packet[0])
		{
			case SOCKET_COMMAND:
				if (size > 0)
					RunCommand(data, size);
				break;

			case SOCKET_CTRL:
				m_control_credit += packet[4];
				if (size > 0)
					RunControl(data, size);
				SendControlReplies();
				break;

			case SOCKET_DATA:
				m_escp2.Write(data, size);
				break;

			default:
				DevCon.WriteLn("Printer: Packet for the unknown socket %02X", packet[0]);
				break;
		}
		return true;
	}

	void EpsonProtocol::SendPacket(u8 socket, u8 credit, std::string_view data)
	{
		const size_t length = HEADER_SIZE + data.size();
		std::string packet = {static_cast<char>(socket), static_cast<char>(socket), static_cast<char>(length >> 8),
			static_cast<char>(length), static_cast<char>(credit), 0};
		packet += data;
		Reply(packet);
	}

	void EpsonProtocol::RunCommand(const u8* data, u32 size)
	{
		const u8 command = data[0];
		const std::string_view parameters(reinterpret_cast<const char*>(data + 1), size - 1);
		std::string reply = {static_cast<char>(command | CMD_REPLY), 0};
		bool send_control = false;

		switch (command)
		{
			case CMD_INIT:
				m_control_credit = 0;
				m_control_replies.clear();
				reply += parameters.substr(0, 1);
				break;

			case CMD_OPEN_CHANNEL: // sockets, packet sizes, maximum credit
				reply += parameters.substr(0, 8);
				break;

			case CMD_CLOSE_CHANNEL:
				reply += parameters.substr(0, 2);
				if (size >= 2 && data[1] == SOCKET_DATA)
				{
					m_escp2.End();
				}
				else if (size >= 2 && data[1] == SOCKET_CTRL)
				{
					m_control_credit = 0;
					m_control_replies.clear();
				}
				break;

			case CMD_CREDIT:
				reply += parameters.substr(0, 2);
				if (size >= 5 && data[1] == SOCKET_CTRL)
				{
					m_control_credit += BE16(data + 3);
					send_control = true;
				}
				break;

			case CMD_CREDIT_REQUEST:
				reply += parameters.substr(0, 4); // as much as it wants
				if (size >= 5 && BE16(data + 3) == 0)
					reply.back() = 1;
				break;

			case CMD_EXIT:
				m_packets = false;
				break;

			case CMD_GET_SOCKET_ID:
			{
				const auto service = std::find_if(std::begin(SERVICES), std::end(SERVICES),
					[&](const Service& s) { return parameters.starts_with(s.name); });
				if (service != std::end(SERVICES))
				{
					reply += static_cast<char>(service->socket);
				}
				else
				{
					reply[1] = 1;
					reply += '\0';
				}
				reply += parameters;
				break;
			}

			case CMD_GET_SERVICE_NAME:
				reply += parameters.substr(0, 1);
				for (const Service& service : SERVICES)
				{
					if (size >= 2 && data[1] == service.socket)
						reply += service.name;
				}
				break;

			case CMD_ENTER:
				break;

			case CMD_ERROR:
				Console.Warning("Printer: The game reported an IEEE 1284.4 error");
				return;

			default:
				DevCon.WriteLn("Printer: Unknown IEEE 1284.4 command %02X", command);
				reply[1] = 1;
				break;
		}

		SendPacket(SOCKET_COMMAND, 1, reply);
		if (send_control)
			SendControlReplies();
	}

	std::string EpsonProtocol::GetStatus() const
	{
		if (m_head == EpsonHead::SixColors)
			return "@BDC ST\r\nST:04;IQ:646464646464;RV:0;AI:CW:03313036343031,MI:00;TC:002B;INK:1101,203E;IG:0108NA;\f";
		return GetBinaryStatus();
	}

	// Without packets, the remote command ST makes the printer send its status all the time. Otherwise the answer is
	// empty: Gran Turismo 4 reads before it sends anything, and waits until the transfer is complete.
	bool EpsonProtocol::GetIdleStatus(std::vector<u8>& status)
	{
		if (!m_packets && m_escp2.IsStatusEnabled())
		{
			const std::string text = GetStatus();
			status.assign(text.begin(), text.end());
		}
		return true;
	}

	std::string EpsonProtocol::GetBinaryStatus() const
	{
		// Fields: type, length, data.
		std::string fields("\x01\x01\x04" // idle
						   "\x06\x02\x00\x00", // paper path
			7);

		// Ink: size of the entries, then the cartridge, the color and the level in percent.
		std::string ink("\x03"
						"\x01\x00\x64"
						"\x03\x01\x64"
						"\x04\x02\x64"
						"\x05\x03\x64",
			13);
		if (m_head == EpsonHead::RedBlue)
			ink += "\x0c\x09\x64\x0d\x0a\x64";
		fields += '\x0f';
		fields += static_cast<char>(ink.size());
		fields += ink;

		fields += std::string_view("\x13\x01\x00" // not cancelled
								   "\x19\x0c\x00\x00\x00\x00\x00unknown", // job
			17);

		std::string status = "@BDC ST2\r\n";
		status += static_cast<char>(fields.size());
		status += static_cast<char>(fields.size() >> 8);
		return status + fields;
	}

	// Two letters, 16 bit little endian length, parameters.
	void EpsonProtocol::RunControl(const u8* data, u32 size)
	{
		if (size < 2)
			return;

		const std::string_view command(reinterpret_cast<const char*>(data), 2);
		DevCon.WriteLn(fmt::format("Printer: Control command {:02X}", fmt::join(data, data + size, " ")));

		std::string reply;
		if (command == "st")
		{
			reply = GetStatus();
		}
		else if (command == "di")
		{
			reply = "@EJL ID\r\n" + m_device_id + "\r\n";
		}
		else if (command == "vi")
		{
			reply = "@BDC PS\r\nVI:1;\f";
		}
		else
		{
			reply = std::string(command) + ":NA;\f";
		}
		m_control_replies.push_back(std::move(reply));
	}

	void EpsonProtocol::SendControlReplies()
	{
		while (!m_control_replies.empty() && m_control_credit > 0)
		{
			m_control_credit--;
			SendPacket(SOCKET_CTRL, 1, m_control_replies.front());
			m_control_replies.pop_front();
		}
	}

	std::unique_ptr<PrinterProtocol> CreateEpsonProtocol(EpsonHead head, std::string device_id, u32 png_dpi)
	{
		return std::make_unique<EpsonProtocol>(head, std::move(device_id), png_dpi);
	}
} // namespace usb_printer
