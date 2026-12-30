// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#ifdef _WIN32
#include "common/RedtapeWindows.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "USB/usb-modem/modem-line.h"

#include "common/Console.h"

#include <algorithm>

namespace usb_modem
{
	static constexpr size_t MAX_TX_QUEUE = 16 * 1024;

#ifdef _WIN32
	static constexpr intptr_t INVALID_SOCK = static_cast<intptr_t>(INVALID_SOCKET);
	static constexpr int SEND_FLAGS = 0;
	static SOCKET Native(intptr_t s) { return static_cast<SOCKET>(s); }
	static void CloseSocket(intptr_t s) { closesocket(Native(s)); }
	static int PollSocket(WSAPOLLFD* fd) { return WSAPoll(fd, 1, 0); }
	using PollFd = WSAPOLLFD;
	static bool SetNonBlocking(intptr_t s)
	{
		u_long mode = 1;
		return ioctlsocket(Native(s), FIONBIO, &mode) == 0;
	}
	static bool WouldBlock()
	{
		const int err = WSAGetLastError();
		return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
	}

	struct WinsockUser
	{
		WinsockUser()
		{
			WSADATA data;
			WSAStartup(MAKEWORD(2, 2), &data);
		}
		~WinsockUser() { WSACleanup(); }
	};
	static void InitSockets() { static WinsockUser user; }
#else
	static constexpr intptr_t INVALID_SOCK = -1;
#ifdef MSG_NOSIGNAL
	static constexpr int SEND_FLAGS = MSG_NOSIGNAL;
#else
	static constexpr int SEND_FLAGS = 0;
#endif
	static int Native(intptr_t s) { return static_cast<int>(s); }
	static void CloseSocket(intptr_t s) { close(Native(s)); }
	static int PollSocket(pollfd* fd) { return poll(fd, 1, 0); }
	using PollFd = pollfd;
	static bool SetNonBlocking(intptr_t s)
	{
		const int flags = fcntl(Native(s), F_GETFL, 0);
		return flags >= 0 && fcntl(Native(s), F_SETFL, flags | O_NONBLOCK) == 0;
	}
	static bool WouldBlock()
	{
		return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS || errno == EINTR;
	}
	static void InitSockets() {}
#endif

	static void SetStreamOptions(intptr_t s)
	{
		const int one = 1;
		setsockopt(Native(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
#ifdef SO_NOSIGPIPE
		setsockopt(Native(s), SOL_SOCKET, SO_NOSIGPIPE, reinterpret_cast<const char*>(&one), sizeof(one));
#endif
	}

	namespace
	{
		class TcpLine final : public Line
		{
		public:
			TcpLine(intptr_t s, Status status)
				: m_socket(s)
				, m_status(status)
			{
			}

			~TcpLine() override
			{
				Flush();
				CloseLine(Status::Closed);
			}

			void Poll() override
			{
				if (m_status == Status::Connecting)
				{
					PollFd fd = {};
					fd.fd = Native(m_socket);
					fd.events = POLLOUT;
					if (PollSocket(&fd) <= 0)
						return;

					int error = 0;
					socklen_t length = sizeof(error);
					if (getsockopt(Native(m_socket), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &length) != 0 || error != 0)
					{
						Console.Warning("Modem: The other side doesn't answer (error %d).", error);
						CloseLine(Status::Refused);
						return;
					}
					m_status = Status::Connected;
				}

				Flush();

				// Notices the end of the connection even when nobody reads.
				if (m_status == Status::Connected)
				{
					char c;
					const auto size = recv(Native(m_socket), &c, 1, MSG_PEEK);
					if (size == 0 || (size < 0 && !WouldBlock()))
						CloseLine(Status::Closed);
				}
			}

			Status GetStatus() const override { return m_status; }
			bool CanWrite() const override { return m_tx.size() < MAX_TX_QUEUE; }

			void Write(const u8* data, size_t size) override
			{
				if (m_status != Status::Connected)
					return;
				m_tx.insert(m_tx.end(), data, data + size);
				Flush();
			}

			void Read(std::vector<u8>& data, size_t max_size) override
			{
				if (m_status != Status::Connected || max_size == 0)
					return;

				const size_t old_size = data.size();
				data.resize(old_size + max_size);
				const auto size = recv(Native(m_socket), reinterpret_cast<char*>(data.data() + old_size), static_cast<int>(max_size), 0);
				const bool failed = size == 0 || (size < 0 && !WouldBlock());
				data.resize(old_size + (size > 0 ? static_cast<size_t>(size) : 0));
				if (failed)
					CloseLine(Status::Closed);
			}

		private:
			void Flush()
			{
				if (m_status != Status::Connected || m_tx.empty())
					return;

				const auto size = send(Native(m_socket), reinterpret_cast<const char*>(m_tx.data()), static_cast<int>(m_tx.size()), SEND_FLAGS);
				if (size > 0)
					m_tx.erase(m_tx.begin(), m_tx.begin() + size);
				else if (size < 0 && !WouldBlock())
					CloseLine(Status::Closed);
			}

			void CloseLine(Status status)
			{
				if (m_socket != INVALID_SOCK)
					CloseSocket(m_socket);
				m_socket = INVALID_SOCK;
				m_status = status;
			}

			intptr_t m_socket;
			Status m_status;
			std::vector<u8> m_tx;
		};
	} // namespace

	std::unique_ptr<Line> CreateTcpLine(const std::string& ip, u16 port)
	{
		InitSockets();

		sockaddr_in address = {};
		address.sin_family = AF_INET;
		address.sin_port = htons(port);
		if (inet_pton(AF_INET, ip.c_str(), &address.sin_addr) != 1)
			return nullptr;

		const intptr_t s = static_cast<intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (s == INVALID_SOCK)
			return nullptr;

		SetStreamOptions(s);
		if (!SetNonBlocking(s) || (connect(Native(s), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 && !WouldBlock()))
		{
			CloseSocket(s);
			return nullptr;
		}
		return std::make_unique<TcpLine>(s, Line::Status::Connecting);
	}

	TcpListener::TcpListener()
		: m_socket(INVALID_SOCK)
	{
	}

	TcpListener::~TcpListener()
	{
		Close();
	}

	bool TcpListener::Listen(u16 port, bool local_only)
	{
		Close();
		InitSockets();

		const intptr_t s = static_cast<intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
		if (s == INVALID_SOCK)
			return false;

#ifndef _WIN32
		// Allows the port to be used again directly after a call. On Windows this would share a port which is in use.
		const int one = 1;
		setsockopt(Native(s), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
		sockaddr_in address = {};
		address.sin_family = AF_INET;
		address.sin_port = htons(port);
		address.sin_addr.s_addr = htonl(local_only ? INADDR_LOOPBACK : INADDR_ANY);
		if (bind(Native(s), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || listen(Native(s), 4) != 0 ||
			!SetNonBlocking(s))
		{
			CloseSocket(s);
			return false;
		}
		m_socket = s;
		return true;
	}

	void TcpListener::Close()
	{
		if (m_socket != INVALID_SOCK)
			CloseSocket(m_socket);
		m_socket = INVALID_SOCK;
	}

	bool TcpListener::IsListening() const
	{
		return m_socket != INVALID_SOCK;
	}

	std::unique_ptr<Line> TcpListener::Accept()
	{
		if (m_socket == INVALID_SOCK)
			return nullptr;

		const intptr_t s = static_cast<intptr_t>(accept(Native(m_socket), nullptr, nullptr));
		if (s == INVALID_SOCK)
			return nullptr;

		SetStreamOptions(s);
		if (!SetNonBlocking(s))
		{
			CloseSocket(s);
			return nullptr;
		}
		return std::make_unique<TcpLine>(s, Line::Status::Connected);
	}
} // namespace usb_modem
