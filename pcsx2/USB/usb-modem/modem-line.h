// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <memory>
#include <string>
#include <vector>

namespace usb_modem
{
	/// What the modem is connected to while it is online. Nothing here blocks, everything runs on the emulation thread.
	class Line
	{
	public:
		enum class Status
		{
			Connecting,
			Connected,
			Refused,
			Closed,
		};

		virtual ~Line() = default;

		/// Sends and receives what is possible at the moment.
		virtual void Poll() = 0;
		virtual Status GetStatus() const = 0;

		/// False if too much data is waiting to be sent.
		virtual bool CanWrite() const = 0;
		virtual void Write(const u8* data, size_t size) = 0;

		/// Appends at most about max_size bytes of received data.
		virtual void Read(std::vector<u8>& data, size_t max_size) = 0;
	};

	/// Another emulator. The data is sent as it is over TCP, like the software for the USB gadget me56ps2-emulator does.
	std::unique_ptr<Line> CreateTcpLine(const std::string& ip, u16 port);

	/// Waits for calls of other emulators.
	class TcpListener
	{
	public:
		TcpListener();
		~TcpListener();
		TcpListener(const TcpListener&) = delete;
		TcpListener& operator=(const TcpListener&) = delete;

		/// With local_only nobody outside of this computer can connect.
		bool Listen(u16 port, bool local_only = false);
		void Close();
		bool IsListening() const;

		/// Returns the line of a new caller, or null.
		std::unique_ptr<Line> Accept();

	private:
		intptr_t m_socket;
	};

	/// An internet provider: a PPP server, the packets go through the socket adapter of DEV9.
	class PppServer
	{
	public:
		virtual ~PppServer() = default;

		/// The server can only be used for one call at a time and has to outlive the line.
		virtual std::unique_ptr<Line> Connect() = 0;

		static std::unique_ptr<PppServer> Create();
	};
} // namespace usb_modem
