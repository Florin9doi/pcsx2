// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Host.h"
#include "IconsFontAwesome.h"
#include "USB/usb-psp/usb-psp.h"
#include "USB/qemu-usb/qusb.h"
#include "USB/qemu-usb/USBinternal.h"
#include "USB/qemu-usb/desc.h"
#include "common/Console.h"
#include "StateWrapper.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/select.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

extern s64 usb_get_clock();
extern int usb_get_ticks_per_second();

namespace usb_psp
{
	static constexpr const char* PSP_HOST = "127.0.0.1";
	static constexpr u16 PSP_PORT = 27015;
	static constexpr u16 PROTOCOL_VERSION = 1;

	static constexpr u32 HEADER_SIZE = 8;
	static constexpr u32 MAX_PAYLOAD = 0x10000;
	static constexpr u32 MAX_ENDPOINTS = 16;

	static constexpr s64 CONNECT_RETRY_MS = 500;
	static constexpr s64 BUSY_RETRY_MS = 2000;
	static constexpr s64 HELLO_TIMEOUT_MS = 5000;
	static constexpr s64 PING_AFTER_MS = 1000;
	static constexpr s64 DEAD_AFTER_MS = 5000;
	static constexpr u32 INTERRUPT_DELAY_MS = 8; // bInterval of the PSP's interrupt endpoint
	static constexpr u32 OUT_HOLD_MS = 8; // emulated time, see OutMustWait

	enum MsgType : u8
	{
		// to the PSP
		MSG_HELLO = 0x01,
		MSG_RESET = 0x02,
		MSG_CONFIGURE = 0x03,
		MSG_SET_INTERFACE = 0x04,
		MSG_CONTROL = 0x05,
		MSG_OUT = 0x06,
		MSG_IN_TOKEN = 0x07,
		MSG_PING = 0x0E,
		MSG_PONG = 0x0F,
		// from the PSP
		MSG_DEVICE_HELLO = 0x81,
		MSG_BUSY = 0x82,
		MSG_ERROR = 0x83,
		MSG_CONTROL_REPLY = 0x85,
		MSG_CREDIT = 0x86,
		MSG_REVOKE = 0x87,
		MSG_IN_DATA = 0x88,
		MSG_DEVICE_PING = 0x8E,
		MSG_DEVICE_PONG = 0x8F,
	};

	using Clock = std::chrono::steady_clock;

	static s64 NowMs()
	{
		return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
	}

	static void PutU16(std::vector<u8>& out, u32 value)
	{
		out.push_back(static_cast<u8>(value));
		out.push_back(static_cast<u8>(value >> 8));
	}

	static void PutU32(std::vector<u8>& out, u32 value)
	{
		for (int i = 0; i < 4; i++)
			out.push_back(static_cast<u8>(value >> (8 * i)));
	}

	static u32 GetU16(const u8* p) { return p[0] | (p[1] << 8); }
	static u32 GetU32(const u8* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<u32>(p[3]) << 24); }

	struct Message
	{
		u8 type = 0;
		u8 endpoint = 0;
		u16 session = 0;
		std::vector<u8> payload;
	};

	static std::vector<u8> Encode(u8 type, u8 endpoint, u16 session, const std::vector<u8>& payload)
	{
		std::vector<u8> buf;
		buf.reserve(HEADER_SIZE + payload.size());
		buf.push_back(type);
		buf.push_back(endpoint);
		PutU16(buf, session);
		PutU32(buf, static_cast<u32>(payload.size()));
		buf.insert(buf.end(), payload.begin(), payload.end());
		return buf;
	}

	// What the PSP is: raw USB descriptors, from its HELLO.
	struct Descriptors
	{
		std::vector<u8> device;           // the 18 bytes
		std::vector<u8> config;           // the configuration followed by its interfaces and endpoints
		std::vector<std::string> strings; // from index 1, UTF-8
	};

	// Used until a PSP is there (the device isn't plugged in then): the device PPSSPP shows for usbpspcm.prx.
	static const u8 builtin_device[] = {
		0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x4c, 0x05, 0xcb, 0x01, 0x00, 0x01, 0x01, 0x02, 0x00, 0x01};
	static const u8 builtin_config[] = {
		0x09, 0x02, 0x27, 0x00, 0x01, 0x01, 0x00, 0xc0, 0x01,
		0x09, 0x04, 0x00, 0x00, 0x03, 0xff, 0x01, 0xff, 0x03,
		0x07, 0x05, 0x81, 0x02, 0x40, 0x00, 0x00,
		0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00,
		0x07, 0x05, 0x83, 0x03, 0x08, 0x00, 0x08};

	static Descriptors BuiltinDescriptors()
	{
		Descriptors desc;
		desc.device.assign(std::begin(builtin_device), std::end(builtin_device));
		desc.config.assign(std::begin(builtin_config), std::end(builtin_config));
		desc.strings = {"Sony", "PSP Type D"};
		return desc;
	}

	// The PSP's HELLO: version, flags, device descriptor, configuration, strings.
	static bool ParseHello(const std::vector<u8>& p, Descriptors& desc)
	{
		size_t pos = 0;
		auto have = [&](size_t n) { return pos + n <= p.size(); };
		if (!have(6) || GetU16(&p[0]) != PROTOCOL_VERSION)
			return false;
		pos = 4;
		const u32 dev_len = GetU16(&p[pos]);
		pos += 2;
		if (dev_len != 18 || !have(dev_len + 2))
			return false;
		desc.device.assign(p.begin() + pos, p.begin() + pos + dev_len);
		pos += dev_len;
		const u32 cfg_len = GetU16(&p[pos]);
		pos += 2;
		if (cfg_len < 9 || !have(cfg_len + 1))
			return false;
		desc.config.assign(p.begin() + pos, p.begin() + pos + cfg_len);
		pos += cfg_len;
		const u32 count = p[pos++];
		desc.strings.clear();
		for (u32 i = 0; i < count; i++)
		{
			if (!have(1))
				return false;
			const u32 len = p[pos++];
			if (!have(len))
				return false;
			desc.strings.emplace_back(reinterpret_cast<const char*>(p.data() + pos), len);
			pos += len;
		}
		return true;
	}

#ifdef _WIN32
	using Socket = SOCKET;
	static constexpr Socket INVALID_SOCK = INVALID_SOCKET;
	static void CloseSocket(Socket s) { closesocket(s); }
	static bool WouldBlock() { return WSAGetLastError() == WSAEWOULDBLOCK; }
	static constexpr int SEND_FLAGS = 0;
#else
	using Socket = int;
	static constexpr Socket INVALID_SOCK = -1;
	static void CloseSocket(Socket s) { close(s); }
	static bool WouldBlock() { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
#ifdef MSG_NOSIGNAL
	static constexpr int SEND_FLAGS = MSG_NOSIGNAL; // a closed peer must not raise SIGPIPE
#else
	static constexpr int SEND_FLAGS = 0;
#endif
#endif

	static void StartSockets()
	{
#ifdef _WIN32
		static std::once_flag once;
		std::call_once(once, [] {
			WSADATA wsa_data;
			WSAStartup(MAKEWORD(2, 2), &wsa_data);
		});
#endif
	}

	// The link to PPSSPP, see PROTOCOL.md (devtools/pspcm) and usb-psp.h. A thread keeps the connection, sends what
	// the device queued and sorts what the PSP sent. The device (the emulation thread) only touches the state below
	// m_mutex, through the functions of this class, and never waits for the PSP: it NAKs its guest instead.
	class PspLink
	{
	public:
		PspLink() { StartSockets(); }
		~PspLink() { Stop(); }

		void Start()
		{
			m_stop = false;
			m_thread = std::thread(&PspLink::ThreadMain, this);
		}

		void Stop()
		{
			m_stop = true;
			if (m_thread.joinable())
				m_thread.join();
			Disconnect();
		}

		// True once PPSSPP answered HELLO: the device is plugged in then.
		bool IsConnected() const { return m_connected; }

		// The descriptors of the connection that was made last, false if they were already taken.
		bool TakeDescriptors(Descriptors& desc)
		{
			std::lock_guard lock(m_mutex);
			if (!m_new_descriptors)
				return false;
			desc = m_descriptors;
			m_new_descriptors = false;
			return true;
		}

		// A new USB session (bus reset after the configuration, loaded state): the PSP is told, and everything of
		// the old one is dropped on both sides.
		void NewSession()
		{
			std::lock_guard lock(m_mutex);
			if (!m_connected)
				return;
			m_session = (m_session == 0xffff) ? 1 : m_session + 1;
			ClearSession();
			// Not sent yet, so not seen by the PSP: they belong to the old session.
			m_out.clear();
			Queue(MSG_RESET, 0, {});
			Console.WriteLn("(USB PSP) bus reset, session %u", m_session);
		}

		void Configure(u8 value)
		{
			std::lock_guard lock(m_mutex);
			Queue(MSG_CONFIGURE, 0, {value});
		}

		void SetInterface(u8 iface, u8 alt)
		{
			std::lock_guard lock(m_mutex);
			Queue(MSG_SET_INTERFACE, 0, {iface, alt});
		}

		// A control request for the PSP's driver. Its reply comes with TakeControlReply.
		void SendControl(const u8 setup[8], const u8* data, u32 size)
		{
			std::lock_guard lock(m_mutex);
			m_ctrl_id = static_cast<u16>(m_ctrl_id + 1);
			m_ctrl_reply.reset();
			std::vector<u8> payload;
			PutU16(payload, m_ctrl_id);
			payload.insert(payload.end(), setup, setup + 8);
			if (data && size)
				payload.insert(payload.end(), data, data + size);
			Queue(MSG_CONTROL, 0, payload);
		}

		// status 0 ok, 1 stall. False while the reply hasn't come.
		bool TakeControlReply(u8& status, std::vector<u8>& data)
		{
			std::lock_guard lock(m_mutex);
			if (!m_ctrl_reply)
				return false;
			status = m_ctrl_reply->first;
			data = std::move(m_ctrl_reply->second);
			m_ctrl_reply.reset();
			return true;
		}

		// Whether the PSP has a receive request for an OUT packet: without one the packet is NAKed.
		bool HasCredit(u8 endpoint)
		{
			std::lock_guard lock(m_mutex);
			return !m_credits[endpoint & 0xf].empty();
		}

		// An OUT packet of the guest. The packets of one transfer are collected until it ends (a short packet, or
		// the size of the credit), then it goes to the PSP. False if there's no credit (NAK).
		bool OutPacket(u8 endpoint, const u8* data, u32 size, u32 max_packet)
		{
			std::lock_guard lock(m_mutex);
			const u32 index = endpoint & 0xf;
			auto& credits = m_credits[index];
			if (credits.empty())
				return false;
			const Credit& credit = credits.front();
			auto& collected = m_collect[index];
			u32 take = size;
			if (collected.size() + take > credit.size)
			{
				Console.Warning("(USB PSP) OUT transfer longer than the PSP's request (%u), cut", credit.size);
				take = credit.size - static_cast<u32>(collected.size());
			}
			collected.insert(collected.end(), data, data + take);

			const bool short_packet = size == 0 || (max_packet && size % max_packet != 0);
			if (short_packet || collected.size() >= credit.size)
			{
				std::vector<u8> payload;
				PutU32(payload, credit.id);
				payload.insert(payload.end(), collected.begin(), collected.end());
				Queue(MSG_OUT, endpoint, payload);
				credits.pop_front();
				collected.clear();
			}
			return true;
		}

		// An IN packet of the guest: the bytes handed out, -1 for a NAK (a token went to the PSP if none waits).
		// A transfer of the PSP ends the guest's transfer when it doesn't fill it.
		int InPacket(u8 endpoint, u8* buf, u32 size, u32 max_packet, bool interrupt)
		{
			std::lock_guard lock(m_mutex);
			const u32 index = endpoint & 0xf;
			auto& queue = m_in[index];
			if (queue.empty())
			{
				if (!m_token[index])
				{
					std::vector<u8> payload;
					PutU32(payload, std::max(size, max_packet));
					Queue(MSG_IN_TOKEN, endpoint, payload);
					m_token[index] = true;
				}
				return -1;
			}

			// The PSP's "closed" interrupt must not overtake the bulk data sent before it. Needs proper testing.
			InTransfer& t = queue.front();
			if (interrupt && NowMs() - t.received_at < INTERRUPT_DELAY_MS)
				return -1;

			const u32 len = std::min<u32>(size, static_cast<u32>(t.data.size()) - t.pos);
			if (len)
				std::memcpy(buf, t.data.data() + t.pos, len);
			t.pos += len;
			if (t.pos >= t.data.size())
				queue.pop_front();
			return static_cast<int>(len);
		}

	private:
		struct Credit
		{
			u32 id;
			u32 size;
		};
		struct InTransfer
		{
			std::vector<u8> data;
			u32 pos = 0;
			s64 received_at = 0;
		};

		// Called with the mutex held.
		void Queue(u8 type, u8 endpoint, const std::vector<u8>& payload)
		{
			if (m_connected)
				m_out.push_back(Encode(type, endpoint, m_session, payload));
		}

		// Called with the mutex held.
		void ClearSession()
		{
			m_ctrl_reply.reset();
			for (u32 i = 0; i < MAX_ENDPOINTS; i++)
			{
				m_credits[i].clear();
				m_collect[i].clear();
				m_in[i].clear();
				m_token[i] = false;
			}
		}

		bool Connect()
		{
			sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(PSP_PORT);
			inet_pton(AF_INET, PSP_HOST, &addr.sin_addr);

			const Socket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
			if (s == INVALID_SOCK)
				return false;

			if (connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0)
			{
				// PPSSPP isn't listening (yet), this is retried
				CloseSocket(s);
				return false;
			}

			const int one = 1;
			setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
#ifdef _WIN32
			u_long mode = 1;
			ioctlsocket(s, FIONBIO, &mode);
#else
#ifdef SO_NOSIGPIPE
			setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
			fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
			m_socket = s;
			m_stream.clear();
			m_last_recv = m_last_send = NowMs();
			return true;
		}

		void Disconnect()
		{
			if (m_socket != INVALID_SOCK)
			{
				shutdown(m_socket, 2 /* both directions */);
				CloseSocket(m_socket);
				m_socket = INVALID_SOCK;
			}
			m_stream.clear();
			std::lock_guard lock(m_mutex);
			m_connected = false;
			m_out.clear();
			ClearSession();
		}

		bool SendAll(const std::vector<u8>& buf)
		{
			size_t sent = 0;
			int stalled = 0;
			while (sent < buf.size())
			{
				const int ret = static_cast<int>(send(m_socket, reinterpret_cast<const char*>(buf.data()) + sent,
					static_cast<int>(buf.size() - sent), SEND_FLAGS));
				if (ret > 0)
				{
					sent += ret;
					stalled = 0;
				}
				else if (ret < 0 && WouldBlock() && stalled++ < 5000)
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(1));
				}
				else
				{
					return false;
				}
			}
			m_last_send = NowMs();
			return true;
		}

		bool Send(u8 type, u8 endpoint, u16 session, const std::vector<u8>& payload)
		{
			return SendAll(Encode(type, endpoint, session, payload));
		}

		// Waits up to timeout_ms for something to read, then reads it into the stream.
		// 1: something came, 0: nothing yet, -1: the connection is closed.
		int Receive(int timeout_ms)
		{
			fd_set read_set;
			FD_ZERO(&read_set);
			FD_SET(m_socket, &read_set);
			timeval timeout = {0, timeout_ms * 1000};
			const int ready = select(static_cast<int>(m_socket) + 1, &read_set, nullptr, nullptr, &timeout);
			if (ready <= 0)
				return ready < 0 && !WouldBlock() ? -1 : 0;

			char buf[4096];
			const int ret = static_cast<int>(recv(m_socket, buf, sizeof(buf), 0));
			if (ret > 0)
			{
				m_stream.insert(m_stream.end(), buf, buf + ret);
				m_last_recv = NowMs();
				return 1;
			}
			return (ret == 0 || !WouldBlock()) ? -1 : 0;
		}

		// The first whole message of the stream. 1: taken, 0: not complete yet, -1: not valid.
		int TakeMessage(Message& msg)
		{
			if (m_stream.size() < HEADER_SIZE)
				return 0;
			const u32 size = GetU32(&m_stream[4]);
			if (size > MAX_PAYLOAD)
				return -1;
			if (m_stream.size() < HEADER_SIZE + size)
				return 0;
			msg.type = m_stream[0];
			msg.endpoint = m_stream[1];
			msg.session = static_cast<u16>(GetU16(&m_stream[2]));
			msg.payload.assign(m_stream.begin() + HEADER_SIZE, m_stream.begin() + HEADER_SIZE + size);
			m_stream.erase(m_stream.begin(), m_stream.begin() + HEADER_SIZE + size);
			return 1;
		}

		// The handshake: HELLO, and the PSP's answer. Returns how long to wait before the next try, 0 if connected.
		s64 Handshake()
		{
			std::vector<u8> hello;
			PutU16(hello, PROTOCOL_VERSION);
			PutU16(hello, 0);
			const char name[] = "PCSX2";
			hello.insert(hello.end(), name, name + sizeof(name) - 1);
			if (!Send(MSG_HELLO, 0, 1, hello))
				return CONNECT_RETRY_MS;

			const s64 start = NowMs();
			while (!m_stop && NowMs() - start < HELLO_TIMEOUT_MS)
			{
				if (Receive(10) < 0)
					return CONNECT_RETRY_MS;
				Message msg;
				int taken;
				while ((taken = TakeMessage(msg)) > 0)
				{
					switch (msg.type)
					{
						case MSG_DEVICE_HELLO:
						{
							Descriptors desc;
							if (!ParseHello(msg.payload, desc))
							{
								Console.Error("(USB PSP) the PSP's HELLO is not valid, using the built-in descriptors");
								desc = BuiltinDescriptors();
							}
							std::lock_guard lock(m_mutex);
							m_session = 1;
							m_ctrl_id = 0;
							ClearSession();
							m_out.clear();
							m_descriptors = std::move(desc);
							m_new_descriptors = true;
							m_connected = true; // the device is plugged in from here
							m_busy_logged = false;
							Console.WriteLn("(USB PSP) connected to PPSSPP");
							return 0;
						}
						case MSG_BUSY:
							if (!m_busy_logged)
								Console.Warning("(USB PSP) PPSSPP is connected to another host, retrying");
							m_busy_logged = true;
							return BUSY_RETRY_MS;
						case MSG_ERROR:
							Console.Error("(USB PSP) PPSSPP refused the connection: %.*s",
								static_cast<int>(msg.payload.size() > 2 ? msg.payload.size() - 2 : 0),
								msg.payload.size() > 2 ? reinterpret_cast<const char*>(msg.payload.data() + 2) : "");
							return BUSY_RETRY_MS;
						case MSG_DEVICE_PING:
							Send(MSG_PONG, 0, 0, {});
							break;
						default:
							break;
					}
				}
				if (taken < 0)
					return CONNECT_RETRY_MS;
			}
			Console.Warning("(USB PSP) no answer to HELLO from PPSSPP");
			return CONNECT_RETRY_MS;
		}

		// A message of the PSP after the handshake. False ends the connection.
		bool Dispatch(Message& msg)
		{
			switch (msg.type)
			{
				case MSG_DEVICE_PING:
					return Send(MSG_PONG, 0, 0, {});
				case MSG_DEVICE_PONG:
					return true;
				case MSG_ERROR:
					Console.Error("(USB PSP) error from PPSSPP: %.*s",
						static_cast<int>(msg.payload.size() > 2 ? msg.payload.size() - 2 : 0),
						msg.payload.size() > 2 ? reinterpret_cast<const char*>(msg.payload.data() + 2) : "");
					return false;
				case MSG_CONTROL_REPLY:
				case MSG_CREDIT:
				case MSG_REVOKE:
				case MSG_IN_DATA:
					break;
				default:
					Console.Error("(USB PSP) unexpected message %02x from PPSSPP", msg.type);
					return false;
			}

			std::lock_guard lock(m_mutex);
			if (msg.session != m_session)
				return true; // of an old session
			const u32 index = msg.endpoint & 0xf;
			switch (msg.type)
			{
				case MSG_CONTROL_REPLY:
					if (msg.payload.size() >= 3 && GetU16(msg.payload.data()) == m_ctrl_id)
						m_ctrl_reply.emplace(msg.payload[2], std::vector<u8>(msg.payload.begin() + 3, msg.payload.end()));
					break;
				case MSG_CREDIT:
					if (msg.payload.size() >= 8)
						m_credits[index].push_back({GetU32(&msg.payload[0]), GetU32(&msg.payload[4])});
					break;
				case MSG_REVOKE:
					if (msg.payload.size() >= 4)
					{
						const u32 id = GetU32(msg.payload.data());
						auto& credits = m_credits[index];
						auto it = std::find_if(credits.begin(), credits.end(), [id](const Credit& c) { return c.id == id; });
						if (it != credits.end())
						{
							// A transfer being collected for it is lost, as with a cancel on the bus.
							if (it == credits.begin())
								m_collect[index].clear();
							credits.erase(it);
						}
					}
					break;
				case MSG_IN_DATA:
					m_in[index].push_back({std::move(msg.payload), 0, NowMs()});
					m_token[index] = false;
					break;
			}
			return true;
		}

		void ThreadMain()
		{
			s64 retry_at = 0;
			while (!m_stop)
			{
				if (m_socket == INVALID_SOCK)
				{
					if (NowMs() < retry_at)
					{
						std::this_thread::sleep_for(std::chrono::milliseconds(20));
						continue;
					}
					if (!Connect())
					{
						retry_at = NowMs() + CONNECT_RETRY_MS;
						continue;
					}
					const s64 wait = Handshake();
					if (wait)
					{
						Disconnect();
						retry_at = NowMs() + wait;
					}
					continue;
				}

				// To the PSP
				bool failed = false;
				std::deque<std::vector<u8>> out;
				{
					std::lock_guard lock(m_mutex);
					out.swap(m_out);
				}
				for (const std::vector<u8>& buf : out)
				{
					if (!SendAll(buf))
					{
						failed = true;
						break;
					}
				}

				// From the PSP. Closing the connection is only seen here, the sends alone don't tell.
				const char* reason = "PSP disconnected";
				while (!failed)
				{
					const int received = Receive(1);
					failed = received < 0;
					if (received <= 0)
						break;
					Message msg;
					int taken;
					while (!failed && (taken = TakeMessage(msg)) > 0)
						failed = !Dispatch(msg);
					if (taken < 0)
					{
						reason = "message too long from PPSSPP";
						failed = true;
					}
				}

				const s64 now = NowMs();
				if (!failed && now - m_last_recv > DEAD_AFTER_MS)
				{
					reason = "nothing from PPSSPP for 5 s";
					failed = true;
				}
				if (!failed && now - m_last_send > PING_AFTER_MS)
					failed = !Send(MSG_PING, 0, 0, {});

				if (failed)
				{
					Console.WriteLn("(USB PSP) %s", reason);
					Disconnect();
					retry_at = NowMs() + CONNECT_RETRY_MS;
				}
			}
		}

		Socket m_socket = INVALID_SOCK;
		std::vector<u8> m_stream; // received bytes not yet forming a whole message, link thread only
		s64 m_last_recv = 0;
		s64 m_last_send = 0;
		bool m_busy_logged = false;

		std::thread m_thread;
		std::atomic<bool> m_stop{false};
		std::atomic<bool> m_connected{false};

		std::mutex m_mutex; // for what follows
		u16 m_session = 0;
		std::deque<std::vector<u8>> m_out; // encoded messages
		Descriptors m_descriptors;
		bool m_new_descriptors = false;
		u16 m_ctrl_id = 0;
		std::optional<std::pair<u8, std::vector<u8>>> m_ctrl_reply;
		std::deque<Credit> m_credits[MAX_ENDPOINTS];
		std::vector<u8> m_collect[MAX_ENDPOINTS]; // the OUT transfer being collected for the oldest credit
		std::deque<InTransfer> m_in[MAX_ENDPOINTS];
		bool m_token[MAX_ENDPOINTS] = {};
	};

	typedef struct PspState
	{
		USBDevice dev{};
		USBDesc desc{};
		USBDescDevice desc_dev{};

		// The strings the descriptors point to, desc.str refers to these.
		std::vector<std::string> strings;
		const char* str_ptrs[256] = {};

		PspLink link;

		// The state of a savestate was loaded: what the guest sees of the bus is from that time, the device is plugged again.
		bool needs_replug = false;

		// The host has configured the device since the last reset (SET_CONFIGURATION).
		bool configured = false;

		// The control request waiting for the PSP (it is NAKed meanwhile, and asked again).
		bool ctrl_pending = false;
		int ctrl_request = 0;
		int ctrl_value = 0;
		int ctrl_index = 0;
		s64 ctrl_done = -1; // usb_get_clock() when the last one was finished, -1 if there was none
	} PspState;

	// The PSP drops bulk data for a port which isn't bound yet. The host binds it with several control requests
	// and sends the data without waiting for the last one. On a real bus they take 1 ms each and are always first,
	// PPSSPP needs longer to answer: the data waits for them, and for the host to send the next one.
	static bool OutMustWait(const PspState* s)
	{
		if (s->ctrl_pending)
			return true;
		return s->ctrl_done >= 0 && usb_get_clock() - s->ctrl_done < usb_get_ticks_per_second() / 1000 * OUT_HOLD_MS;
	}

	// The guest's bus starts over: a new session for the PSP.
	static void NewSession(PspState* s)
	{
		s->ctrl_pending = false;
		s->ctrl_done = -1;
		s->configured = false;
		s->link.NewSession();
	}

	static void psp_handle_reset(USBDevice* dev)
	{
		PspState* s = USB_CONTAINER_OF(dev, PspState, dev);
		s->ctrl_pending = false;
		s->ctrl_done = -1;

		// A bus reset deconfigures a real PSP. The PS2's usbd resets the bus when it is loaded again (B-Boy loads it
		// each time its USB menu is opened), without a new session the game's old one stays bound and the new one
		// fails. The first reset of an enumeration comes before the configuration, that one is no new session.
		if (s->configured)
			NewSession(s);
	}

	static void psp_handle_control(USBDevice* dev, USBPacket* p, int request, int value,
		int index, int length, uint8_t* data)
	{
		PspState* s = USB_CONTAINER_OF(dev, PspState, dev);
		const u8 request_type = static_cast<u8>(request >> 8);

		if ((request_type & USB_TYPE_MASK) != USB_TYPE_STANDARD)
		{
			// For the PSP's driver. Its answer comes later: the request goes out once, and the host asks again (the
			// NAK) until it is there.
			const bool in = (request_type & USB_DIR_IN) != 0;
			if (!s->ctrl_pending || s->ctrl_request != request || s->ctrl_value != value || s->ctrl_index != index)
			{
				if (!s->link.IsConnected())
				{
					p->status = USB_RET_STALL;
					return;
				}
				const u8 setup[8] = {request_type, static_cast<u8>(request), static_cast<u8>(value), static_cast<u8>(value >> 8),
					static_cast<u8>(index), static_cast<u8>(index >> 8), static_cast<u8>(length), static_cast<u8>(length >> 8)};
				s->link.SendControl(setup, in ? nullptr : data, in ? 0 : static_cast<u32>(length));
				s->ctrl_pending = true;
				s->ctrl_request = request;
				s->ctrl_value = value;
				s->ctrl_index = index;
				p->status = USB_RET_NAK;
				return;
			}

			u8 status;
			std::vector<u8> reply;
			if (!s->link.TakeControlReply(status, reply))
			{
				if (!s->link.IsConnected())
				{
					s->ctrl_pending = false;
					p->status = USB_RET_STALL;
					return;
				}
				p->status = USB_RET_NAK;
				return;
			}
			s->ctrl_pending = false;
			s->ctrl_done = usb_get_clock();
			if (status != 0)
			{
				p->status = USB_RET_STALL;
				return;
			}
			if (in)
			{
				// What the PSP sent, which can be less than the host asked for.
				const u32 len = std::min<u32>(static_cast<u32>(reply.size()), static_cast<u32>(length));
				if (len)
					std::memcpy(data, reply.data(), len);
				p->actual_length = len;
			}
			return;
		}

		// The standard requests are answered from the descriptors. The PSP's driver is told about its configuration.
		const int ret = usb_desc_handle_control(dev, p, request, value, index, length, data);
		if (ret < 0)
		{
			p->status = USB_RET_STALL;
			return;
		}
		if (request == (DeviceOutRequest | USB_REQ_SET_CONFIGURATION))
		{
			s->configured = (value != 0);
			s->link.Configure(static_cast<u8>(value));
		}
		else if (request == (InterfaceOutRequest | USB_REQ_SET_INTERFACE))
		{
			s->link.SetInterface(static_cast<u8>(index), static_cast<u8>(value));
		}
	}

	static void psp_handle_data(USBDevice* dev, USBPacket* p)
	{
		PspState* s = USB_CONTAINER_OF(dev, PspState, dev);
		const u8 endpoint = static_cast<u8>(p->ep->nr | (p->pid == USB_TOKEN_IN ? USB_DIR_IN : USB_DIR_OUT));
		const u32 max_packet = p->ep->max_packet_size > 0 ? static_cast<u32>(p->ep->max_packet_size) : 64;

		if (p->ep->nr == 0 || p->ep->type == USB_ENDPOINT_XFER_INVALID)
		{
			p->status = USB_RET_STALL;
			return;
		}

		switch (p->pid)
		{
			case USB_TOKEN_IN:
			{
				std::vector<u8> buf(p->buffer_size);
				const int len = s->link.InPacket(endpoint, buf.data(), static_cast<u32>(buf.size()), max_packet,
					p->ep->type == USB_ENDPOINT_XFER_INT);
				if (len < 0)
				{
					// Nothing yet, the PSP was asked. The host polls again.
					p->status = USB_RET_NAK;
					return;
				}
				usb_packet_copy(p, buf.data(), len);
				break;
			}
			case USB_TOKEN_OUT:
			{
				if (!s->link.IsConnected())
				{
					p->status = USB_RET_STALL;
					return;
				}
				// No receive request in the PSP, or its port may not be bound yet: the PSP NAKs, as on the bus.
				if (OutMustWait(s) || !s->link.HasCredit(endpoint))
				{
					p->status = USB_RET_NAK;
					return;
				}

				std::vector<u8> buf(p->buffer_size);
				if (!buf.empty())
					usb_packet_copy(p, buf.data(), buf.size());
				if (!s->link.OutPacket(endpoint, buf.data(), static_cast<u32>(buf.size()), max_packet))
					Console.Warning("(USB PSP) the PSP took its request back, an OUT packet is lost");
				break;
			}
			default:
				p->status = USB_RET_STALL;
				break;
		}
	}

	static void psp_handle_destroy(USBDevice* dev)
	{
		PspState* s = USB_CONTAINER_OF(dev, PspState, dev);
		delete s;
	}

	// Makes the device what the descriptors say. Only done while it is unplugged: the guest holds nothing of it then.
	static bool ApplyDescriptors(PspState* s, const Descriptors& desc)
	{
		USBDesc new_desc{};
		USBDescDevice new_dev{};
		if (usb_desc_parse_dev(desc.device.data(), static_cast<int>(desc.device.size()), new_desc, new_dev) < 0 ||
			usb_desc_parse_config(desc.config.data(), static_cast<int>(desc.config.size()), new_dev) < 0)
		{
			return false;
		}

		s->strings.clear();
		s->strings.push_back(""); // index 0 is the language
		for (const std::string& str : desc.strings)
			s->strings.push_back(str);
		std::fill(std::begin(s->str_ptrs), std::end(s->str_ptrs), nullptr);
		for (size_t i = 0; i < s->strings.size() && i < std::size(s->str_ptrs); i++)
			s->str_ptrs[i] = s->strings[i].c_str();

		s->desc_dev = std::move(new_dev);
		s->desc.id = new_desc.id;
		s->desc.full = &s->desc_dev;
		s->desc.str = s->str_ptrs;
		return true;
	}

	USBDevice* PspDevice::CreateDevice(SettingsInterface& si, u32 port, u32 subtype) const
	{
		PspState* s = new PspState();

		// The built-in descriptors until a PSP is there, the device is plugged in only then.
		if (!ApplyDescriptors(s, BuiltinDescriptors()))
		{
			psp_handle_destroy(&s->dev);
			return nullptr;
		}

		s->dev.speed = USB_SPEED_FULL;
		s->dev.klass.handle_attach = usb_desc_attach;
		s->dev.klass.handle_reset = psp_handle_reset;
		s->dev.klass.handle_control = psp_handle_control;
		s->dev.klass.handle_data = psp_handle_data;
		s->dev.klass.unrealize = psp_handle_destroy;
		s->dev.klass.usb_desc = &s->desc;
		s->dev.klass.product_desc = "PSP";

		usb_desc_init(&s->dev);
		usb_ep_init(&s->dev);

		s->link.Start();
		return &s->dev;
	}

	void PspDevice::Poll(USBDevice* dev, USBPort* port) const
	{
		PspState* s = USB_CONTAINER_OF(dev, PspState, dev);

		// A loaded state brings the bus of its time: unplug, the device is plugged again below if the PSP is there.
		if (s->needs_replug)
		{
			s->needs_replug = false;
			if (dev->attached && dev->state != USB_STATE_NOTATTACHED)
				usb_detach(port);
			dev->attached = false;
		}

		const bool connected = s->link.IsConnected();
		if (connected && !dev->attached)
		{
			Descriptors desc;
			if (s->link.TakeDescriptors(desc) && !ApplyDescriptors(s, desc))
			{
				Console.Error("(USB PSP) the descriptors of the PSP are not valid, using the built-in ones");
				ApplyDescriptors(s, BuiltinDescriptors());
			}

			Console.WriteLn("(USB PSP) plugging the PSP in");
			s->ctrl_pending = false;
			s->configured = false;
			dev->attached = true;
			usb_attach(port);
		}
		else if (!connected && dev->attached)
		{
			Console.WriteLn("(USB PSP) unplugging the PSP");
			if (dev->state != USB_STATE_NOTATTACHED)
				usb_detach(port);
			dev->attached = false;
			dev->addr = 0;
			dev->remote_wakeup = 0;
			s->ctrl_pending = false;
		}
	}

	void PspDevice::StateReattached(USBDevice* dev) const
	{
		// The guest's bus is the one of the state, the PSP has to start over too. The connection stays.
		PspState* s = USB_CONTAINER_OF(dev, PspState, dev);
		NewSession(s);
		s->needs_replug = true;
	}

	const char* PspDevice::Name() const
	{
		return TRANSLATE_NOOP("USB", "PSP (USB link to PPSSPP)");
	}

	const char* PspDevice::TypeName() const
	{
		return "psp";
	}

	const char* PspDevice::IconName() const
	{
		return ICON_FA_PLUG;
	}

	bool PspDevice::Freeze(USBDevice* dev, StateWrapper& sw) const
	{
		// The link to PPSSPP is not part of a state. A loaded one starts a new session (what was in flight is dropped)
		// and plugs the device in again, the connection stays.
		if (!sw.DoMarker("PspDevice"))
			return false;

		if (sw.IsReading())
		{
			PspState* s = USB_CONTAINER_OF(dev, PspState, dev);
			NewSession(s);
			s->needs_replug = true;
		}
		return true;
	}
} // namespace usb_psp
