// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/usb-modem/modem-line.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class StateWrapper;

// USB.cpp, in IOP cycles
extern s64 usb_get_clock();
extern int usb_get_ticks_per_second();

namespace usb_modem
{
	/// The part which is the same for all modems: AT commands, calls and the data between the console and the line.
	class Modem
	{
	public:
		struct Settings
		{
			std::string provider_numbers; // Separated by commas
			u16 listen_port = 0; // 0 = can't be called

			bool operator==(const Settings&) const = default;
		};

		/// Returns the text of an ATI command.
		using InfoCallback = std::string_view (*)(u32 number);

		explicit Modem(InfoCallback info);

		void SetSettings(const Settings& settings);

		/// USB reset
		void Reset();

		/// Has to be called regularly.
		void Poll();

		bool CanWrite() const;
		void Write(const u8* data, size_t size);

		/// Returns the number of bytes for the console, at most size.
		size_t Read(u8* data, size_t size);
		bool HasData() const { return !m_tx.empty(); }

		/// Data terminal ready, dropping it hangs up.
		void SetDtr(bool dtr);

		bool HasCarrier() const { return m_state == State::Online || m_state == State::OnlineCommand; }

		void DoState(StateWrapper& sw);

	private:
		enum class State
		{
			Command,
			Dialing,
			Online,
			OnlineCommand, // after +++
		};

		enum class Result : u8
		{
			Ok = 0,
			Connect = 1,
			Ring = 2,
			NoCarrier = 3,
			Error = 4,
			Busy = 7,
		};

		void ResetConfig();
		void HandleLine(const std::string& line);
		std::optional<Result> HandleCommands(std::string_view commands);
		std::optional<Result> Dial(std::string_view number);
		std::optional<Result> Answer();
		std::optional<Result> ReturnOnline();
		void HangUp();

		void PollCaller(u64 now);
		void PollEscape(u64 now);

		void Send(std::string_view text);
		void SendText(std::string_view text);
		void SendResult(Result result);

		InfoCallback m_info;
		Settings m_settings;
		State m_state = State::Command;
		bool m_dtr = false;
		bool m_used = false; // The game has sent something, so it is ready for calls.

		// Configuration
		bool m_echo = true;
		bool m_verbose = true;
		bool m_quiet = false;
		std::array<u8, 32> m_registers{};

		std::string m_command;
		std::vector<u8> m_tx; // to the console

		std::unique_ptr<PppServer> m_ppp; // Has to outlive the lines.
		std::unique_ptr<Line> m_line;
		u64 m_dial_time = 0;
		u64 m_connected_time = 0;

		TcpListener m_listener;
		bool m_listen_failed = false;
		std::unique_ptr<Line> m_incoming;
		u64 m_next_ring = 0;
		u32 m_rings = 0;

		u32 m_escape_count = 0;
		u64 m_last_write = 0;
	};
} // namespace usb_modem
