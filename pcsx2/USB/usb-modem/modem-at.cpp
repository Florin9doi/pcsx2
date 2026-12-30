// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-modem/modem-at.h"

#include "Host.h"
#include "IconsPromptFont.h"
#include "StateWrapper.h"

#include "common/Console.h"
#include "common/StringUtil.h"

#include "fmt/format.h"

#include <algorithm>
#include <cctype>

namespace usb_modem
{
	static constexpr u16 DEFAULT_PORT = 10023;

	static constexpr size_t MAX_COMMAND_LENGTH = 256;
	static constexpr size_t TX_BUFFER_SIZE = 1024;

	static constexpr u32 RING_INTERVAL_MS = 3000;
	static constexpr u32 MAX_RINGS = 20;
	// A line which is busy is closed directly after it was opened.
	static constexpr u32 CONNECT_DELAY_MS = 500;

	enum Register : u8
	{
		REG_AUTO_ANSWER = 0,
		REG_RING_COUNT = 1,
		REG_ESCAPE = 2,
		REG_CR = 3,
		REG_LF = 4,
		REG_BACKSPACE = 5,
		REG_CARRIER_WAIT = 7, // seconds
		REG_ESCAPE_GUARD = 12, // 20 ms
	};

	static u64 Milliseconds(u64 ms)
	{
		return ms * static_cast<u64>(usb_get_ticks_per_second()) / 1000;
	}

	static u64 Now()
	{
		return static_cast<u64>(usb_get_clock());
	}

	static bool IsDigit(char c)
	{
		return c >= '0' && c <= '9';
	}

	static std::string OnlyDigits(std::string_view text)
	{
		std::string digits;
		std::copy_if(text.begin(), text.end(), std::back_inserter(digits), IsDigit);
		return digits;
	}

	struct Address
	{
		std::string ip;
		u16 port;
	};

	/// Parses 127-0-0-1-12345, the port is optional. If the game removes the separators: 12700000000112345
	static std::optional<Address> ParseAddress(std::string_view number)
	{
		std::vector<std::string> groups;
		bool in_group = false;
		for (const char c : number)
		{
			if (!IsDigit(c))
			{
				in_group = false;
				continue;
			}
			if (!in_group)
				groups.emplace_back();
			groups.back().push_back(c);
			in_group = true;
		}

		if (groups.size() == 1 && groups[0].size() >= 13 && groups[0].size() <= 17)
		{
			const std::string digits = groups[0];
			groups.clear();
			for (size_t i = 0; i < 4; i++)
				groups.push_back(digits.substr(i * 3, 3));
			groups.push_back(digits.substr(12));
		}
		if (groups.size() != 4 && groups.size() != 5)
			return std::nullopt;

		std::array<u32, 5> values = {0, 0, 0, 0, DEFAULT_PORT};
		for (size_t i = 0; i < groups.size(); i++)
		{
			const std::optional<u32> value = (groups[i].size() <= 5) ? StringUtil::FromChars<u32>(groups[i]) : std::nullopt;
			if (!value.has_value() || value.value() > (i < 4 ? 255u : 65535u))
				return std::nullopt;
			values[i] = value.value();
		}
		if (values[4] == 0)
			return std::nullopt;

		return Address{fmt::format("{}.{}.{}.{}", values[0], values[1], values[2], values[3]), static_cast<u16>(values[4])};
	}

	static bool IsProviderNumber(const std::string& provider_numbers, std::string_view number)
	{
		// A comma is a pause, for example after the digit for an outside line or before an extension.
		std::vector<std::string> dialed = {OnlyDigits(number)};
		if (number.find(',') != std::string_view::npos)
		{
			dialed.push_back(OnlyDigits(number.substr(0, number.find(','))));
			dialed.push_back(OnlyDigits(number.substr(number.rfind(',') + 1)));
		}

		for (const std::string_view entry : StringUtil::SplitString(provider_numbers, ','))
		{
			const std::string digits = OnlyDigits(entry);
			if (!digits.empty() && std::find(dialed.begin(), dialed.end(), digits) != dialed.end())
				return true;
		}
		return false;
	}

	Modem::Modem(InfoCallback info)
		: m_info(info)
	{
		ResetConfig();
	}

	void Modem::SetSettings(const Settings& settings)
	{
		if (settings.listen_port != m_settings.listen_port)
		{
			m_listener.Close();
			m_listen_failed = false;
		}
		m_settings = settings;
	}

	void Modem::ResetConfig()
	{
		m_echo = true;
		m_verbose = true;
		m_quiet = false;
		m_registers.fill(0);
		m_registers[REG_ESCAPE] = '+';
		m_registers[REG_CR] = '\r';
		m_registers[REG_LF] = '\n';
		m_registers[REG_BACKSPACE] = '\b';
		m_registers[REG_CARRIER_WAIT] = 50;
		m_registers[REG_ESCAPE_GUARD] = 50;
	}

	void Modem::Reset()
	{
		HangUp();
		m_incoming.reset();
		m_command.clear();
		m_tx.clear();
		m_dtr = false;
		m_used = false;
		m_listener.Close();
		m_listen_failed = false;
		ResetConfig();
	}

	void Modem::SetDtr(bool dtr)
	{
		if (m_dtr && !dtr)
		{
			if (m_state != State::Command)
				Console.WriteLn("Modem: The game hangs up (DTR).");
			HangUp();
		}
		m_dtr = dtr;
	}

	void Modem::HangUp()
	{
		if (m_state != State::Command)
			m_tx.clear();
		m_line.reset();
		m_state = State::Command;
		m_escape_count = 0;
		m_command.clear();
	}

	void Modem::Poll()
	{
		const u64 now = Now();
		PollCaller(now);

		if (!m_line)
			return;
		m_line->Poll();
		const Line::Status status = m_line->GetStatus();

		if (m_state == State::Dialing)
		{
			if (status == Line::Status::Connecting)
			{
				if (now - m_dial_time < Milliseconds(std::max<u32>(m_registers[REG_CARRIER_WAIT], 1) * 1000))
					return;
				Console.Warning("Modem: No answer.");
				HangUp();
				SendResult(Result::NoCarrier);
			}
			else if (status != Line::Status::Connected)
			{
				Console.WriteLn("Modem: Busy.");
				HangUp();
				SendResult(Result::Busy);
			}
			else if (m_connected_time == 0)
			{
				m_connected_time = now;
			}
			else if (now - m_connected_time >= Milliseconds(CONNECT_DELAY_MS))
			{
				Console.WriteLn("Modem: Connected.");
				SendResult(Result::Connect);
				m_state = State::Online;
				m_escape_count = 0;
				m_last_write = now;
			}
			return;
		}

		PollEscape(now);

		if (m_state == State::Online && m_tx.size() < TX_BUFFER_SIZE)
			m_line->Read(m_tx, TX_BUFFER_SIZE - m_tx.size());

		// The rest of the data has to reach the game before the carrier is lost.
		if (m_line->GetStatus() != Line::Status::Connected && m_tx.empty())
		{
			Console.WriteLn("Modem: The other side has hung up.");
			HangUp();
			SendResult(Result::NoCarrier);
		}
	}

	void Modem::PollCaller(u64 now)
	{
		// Not before the game uses the modem, so other instances get a busy signal instead of silence.
		if (m_used && m_settings.listen_port != 0 && !m_listener.IsListening() && !m_listen_failed)
		{
			if (m_listener.Listen(m_settings.listen_port))
			{
				Console.WriteLn("Modem: Waiting for calls on port %u.", m_settings.listen_port);
			}
			else
			{
				m_listen_failed = true;
				Host::AddIconOSDMessage("ModemListen", ICON_PF_PHONE,
					fmt::format(TRANSLATE_FS("USB", "Modem: Port {} is already in use, nobody can call this modem."), m_settings.listen_port),
					Host::OSD_ERROR_DURATION);
			}
		}

		if (std::unique_ptr<Line> caller = m_listener.Accept())
		{
			// Otherwise it is closed again, which is the busy signal.
			if (!m_line && !m_incoming)
			{
				Console.WriteLn("Modem: Incoming call.");
				m_incoming = std::move(caller);
				m_next_ring = now;
				m_rings = 0;
			}
		}

		if (!m_incoming)
			return;

		m_incoming->Poll();
		if (m_incoming->GetStatus() != Line::Status::Connected || m_rings >= MAX_RINGS)
		{
			Console.WriteLn("Modem: Missed the call.");
			m_incoming.reset();
			m_registers[REG_RING_COUNT] = 0;
			return;
		}

		// Doesn't ring while the reply to a command is still in the buffer.
		if (now >= m_next_ring && m_tx.empty() && m_state == State::Command)
		{
			m_next_ring = now + Milliseconds(RING_INTERVAL_MS);
			m_rings++;
			m_registers[REG_RING_COUNT] = static_cast<u8>(m_rings);
			SendResult(Result::Ring);
			if (m_registers[REG_AUTO_ANSWER] != 0 && m_rings >= m_registers[REG_AUTO_ANSWER])
				Answer();
		}
	}

	void Modem::PollEscape(u64 now)
	{
		if (m_state != State::Online || m_escape_count != 3 ||
			now - m_last_write < Milliseconds(m_registers[REG_ESCAPE_GUARD] * 20))
		{
			return;
		}
		m_escape_count = 0;
		m_state = State::OnlineCommand;
		SendResult(Result::Ok);
	}

	bool Modem::CanWrite() const
	{
		return m_state != State::Online || m_line->CanWrite();
	}

	void Modem::Write(const u8* data, size_t size)
	{
		m_used = true;

		if (m_state == State::Online)
		{
			const u64 now = Now();
			// Three escape characters with a pause before and after them. They are also sent to the other side.
			const bool only_escape = m_registers[REG_ESCAPE] < 128 && std::all_of(data, data + size, [this](u8 c) { return c == m_registers[REG_ESCAPE]; });
			if (!only_escape)
				m_escape_count = 0;
			else if (m_escape_count != 0 || now - m_last_write >= Milliseconds(m_registers[REG_ESCAPE_GUARD] * 20))
				m_escape_count = static_cast<u32>(std::min<size_t>(m_escape_count + size, 4));
			m_last_write = now;
			m_line->Write(data, size);
			return;
		}

		// A real modem would stop dialing.
		if (m_state == State::Dialing)
			return;

		for (size_t i = 0; i < size; i++)
		{
			const u8 c = data[i];
			if (m_echo && c != 0)
				m_tx.push_back(c);

			if (c == m_registers[REG_CR])
			{
				const std::string line = std::move(m_command);
				m_command.clear();
				HandleLine(line);
				if (m_state == State::Online || m_state == State::Dialing)
					break;
			}
			else if (c == m_registers[REG_BACKSPACE])
			{
				if (!m_command.empty())
					m_command.pop_back();
			}
			else if (c >= 0x20 && c < 0x7f && m_command.size() < MAX_COMMAND_LENGTH)
			{
				m_command.push_back(static_cast<char>(c));
			}
		}
	}

	size_t Modem::Read(u8* data, size_t size)
	{
		size = std::min(size, m_tx.size());
		std::copy_n(m_tx.begin(), size, data);
		m_tx.erase(m_tx.begin(), m_tx.begin() + size);
		return size;
	}

	void Modem::HandleLine(const std::string& line)
	{
		// Anything before AT is left over from something else.
		std::string upper = line;
		std::transform(upper.begin(), upper.end(), upper.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
		const size_t start = upper.find("AT");
		if (start == std::string::npos)
			return;

		DevCon.WriteLn("Modem: %s", upper.c_str() + start);
		const std::optional<Result> result = HandleCommands(std::string_view(upper).substr(start + 2));
		if (result.has_value())
			SendResult(result.value());
	}

	std::optional<Modem::Result> Modem::HandleCommands(std::string_view commands)
	{
		size_t pos = 0;
		const auto read_number = [&commands, &pos]() {
			u32 value = 0;
			while (pos < commands.size() && IsDigit(commands[pos]))
				value = std::min<u32>(value * 10 + (commands[pos++] - '0'), 0xffff);
			return value;
		};

		while (pos < commands.size())
		{
			const char command = commands[pos++];
			switch (command)
			{
				case ' ':
				case ';':
					break;

				case 'A':
					return Answer();

				case 'D':
					return Dial(commands.substr(pos));

				case 'E':
					m_echo = read_number() != 0;
					break;

				case 'H':
					if (read_number() == 0)
					{
						if (m_line)
							Console.WriteLn("Modem: The game hangs up (ATH).");
						HangUp();
						m_incoming.reset();
					}
					break;

				case 'I':
				{
					const std::string_view text = m_info(read_number());
					if (!text.empty())
						SendText(text);
					break;
				}

				case 'O':
					read_number();
					return ReturnOnline();

				case 'Q':
					m_quiet = read_number() != 0;
					break;

				case 'S':
				{
					const u32 number = read_number();
					if (pos < commands.size() && commands[pos] == '=')
					{
						pos++;
						const u32 value = read_number();
						if (value > 255)
							return Result::Error;
						if (number < m_registers.size())
							m_registers[number] = static_cast<u8>(value);
					}
					else if (pos < commands.size() && commands[pos] == '?')
					{
						pos++;
						SendText(fmt::format("{:03}", number < m_registers.size() ? m_registers[number] : 0));
					}
					break;
				}

				case 'V':
					m_verbose = read_number() != 0;
					break;

				case 'Z':
					read_number();
					HangUp();
					ResetConfig();
					break;

				case '&':
					if (pos < commands.size())
					{
						const char extended = commands[pos++];
						read_number();
						if (extended == 'F')
							ResetConfig();
					}
					break;

				case '%':
				case '\\':
				case '*':
				case ')':
				case '-':
					// One letter and a number, or an assignment
					if (pos < commands.size())
						pos++;
					if (pos < commands.size() && commands[pos] == '=')
						pos++;
					read_number();
					break;

				case '+':
				case '#':
					// Has a name of any length and ends with a semicolon.
					pos = std::min(commands.find(';', pos), commands.size());
					break;

				default:
					// Speaker volume, modulation, result code selection and so on
					read_number();
					break;
			}
		}
		return Result::Ok;
	}

	std::optional<Modem::Result> Modem::Dial(std::string_view number)
	{
		if (m_line)
			return Result::Error;

		Console.WriteLn("Modem: Dialing %s", std::string(number).c_str());

		if (IsProviderNumber(m_settings.provider_numbers, number))
		{
			if (!m_ppp)
				m_ppp = PppServer::Create();
			m_line = m_ppp->Connect();
		}
		else if (const std::optional<Address> address = ParseAddress(number); address.has_value())
		{
			Console.WriteLn("Modem: Calling %s:%u", address->ip.c_str(), address->port);
			m_line = CreateTcpLine(address->ip, address->port);
		}
		else
		{
			Host::AddIconOSDMessage("ModemNumber", ICON_PF_PHONE,
				fmt::format(TRANSLATE_FS("USB", "Modem: Can't call {}. Use {} for the internet or an address like 127-0-0-1-{} for another player."),
					number, m_settings.provider_numbers, DEFAULT_PORT),
				Host::OSD_ERROR_DURATION);
		}

		if (!m_line)
			return Result::NoCarrier;

		m_state = State::Dialing;
		m_dial_time = Now();
		m_connected_time = 0;
		return std::nullopt;
	}

	std::optional<Modem::Result> Modem::Answer()
	{
		if (m_line)
			return Result::Error;
		if (!m_incoming)
			return Result::NoCarrier;

		Console.WriteLn("Modem: Answering the call.");
		m_line = std::move(m_incoming);
		m_registers[REG_RING_COUNT] = 0;
		m_state = State::Dialing;
		m_dial_time = Now();
		m_connected_time = 0;
		return std::nullopt;
	}

	std::optional<Modem::Result> Modem::ReturnOnline()
	{
		if (m_state != State::OnlineCommand)
			return Result::NoCarrier;
		SendResult(Result::Connect);
		m_state = State::Online;
		return std::nullopt;
	}

	void Modem::Send(std::string_view text)
	{
		m_tx.insert(m_tx.end(), text.begin(), text.end());
	}

	void Modem::SendText(std::string_view text)
	{
		const char cr = static_cast<char>(m_registers[REG_CR]);
		const char lf = static_cast<char>(m_registers[REG_LF]);
		const char line_end[] = {cr, lf};
		if (m_verbose)
			Send({line_end, sizeof(line_end)});
		Send(text);
		Send({line_end, sizeof(line_end)});
	}

	void Modem::SendResult(Result result)
	{
		if (m_quiet)
			return;

		if (!m_verbose)
		{
			Send(fmt::format("{}{}", static_cast<u32>(result), static_cast<char>(m_registers[REG_CR])));
			return;
		}

		switch (result)
		{
			case Result::Ok:
				SendText("OK");
				break;
			case Result::Connect:
				SendText("CONNECT 57600 V42");
				break;
			case Result::Ring:
				SendText("RING");
				break;
			case Result::NoCarrier:
				SendText("NO CARRIER");
				break;
			case Result::Error:
				SendText("ERROR");
				break;
			case Result::Busy:
				SendText("BUSY");
				break;
		}
	}

	void Modem::DoState(StateWrapper& sw)
	{
		bool in_call = m_state != State::Command;

		sw.Do(&in_call);
		sw.Do(&m_dtr);
		sw.Do(&m_used);
		sw.Do(&m_echo);
		sw.Do(&m_verbose);
		sw.Do(&m_quiet);
		sw.DoBytes(m_registers.data(), m_registers.size());
		sw.Do(&m_command);

		if (sw.IsReading())
		{
			// A call can't be continued. All times are from another clock as well.
			const std::string command = std::move(m_command);
			HangUp();
			m_command = command;
			m_incoming.reset();
			m_tx.clear();
			if (in_call)
				SendResult(Result::NoCarrier);
		}
	}
} // namespace usb_modem
