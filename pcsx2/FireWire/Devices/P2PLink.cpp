// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "FireWire/Devices/P2PLink.h"

#include "Host.h"
#include "common/Console.h"

#include <algorithm>
#include <cstring>

namespace FireWire::Devices
{
	namespace
	{
		constexpr const char* P2P_TYPE_NAME = "P2PLink";
		constexpr s32 DEFAULT_BASE_PORT = 2101;
		constexpr s32 DEFAULT_MAX_NODES = 6;
		constexpr u16 PROTOCOL_VERSION = 1;

		// IOP cycles between network polls (~0.5ms at 36.864MHz) and the minimum gap when polling from register accesses.
		constexpr u64 POLL_INTERVAL_CYCLES = 18432;
		constexpr u64 MIN_POLL_GAP_CYCLES = 2048;
		constexpr auto CONNECT_TIMEOUT = std::chrono::milliseconds(1000);
		constexpr u32 MAX_FRAME_SIZE = 64 * 1024;
		constexpr u32 PACKET_LOG_LIMIT = 4096;

		enum FrameType : u8
		{
			FRAME_HELLO = 1, // u16 listening port, u16 protocol version
			FRAME_PACKET = 2, // u32 quads[] in the receiver's UBUF RX layout
			FRAME_BUS_RESET = 3, // no payload
		};

		constexpr u32 LOCAL_BUS_ID = 0x3ff;
		constexpr u32 BROADCAST_PHY_ID = 0x3f;
		constexpr u32 ACK_COMPLETE = 1;
		constexpr u32 ACK_PENDING = 2;
		constexpr u32 TCODE_PHY_PACKET = 0xe;

		u32 s_packet_log_count = 0;

#ifdef _WIN32
		constexpr intptr_t INVALID_SOCK = static_cast<intptr_t>(INVALID_SOCKET);
		SOCKET Native(intptr_t s) { return static_cast<SOCKET>(s); }
		void CloseSocket(intptr_t s) { closesocket(Native(s)); }
		bool SetNonBlocking(intptr_t s)
		{
			u_long mode = 1;
			return ioctlsocket(Native(s), FIONBIO, &mode) == 0;
		}
		bool LastErrorWouldBlock()
		{
			const int err = WSAGetLastError();
			return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
		}
#else
		constexpr intptr_t INVALID_SOCK = -1;
		int Native(intptr_t s) { return static_cast<int>(s); }
		void CloseSocket(intptr_t s) { close(Native(s)); }
		bool SetNonBlocking(intptr_t s)
		{
			const int flags = fcntl(Native(s), F_GETFL, 0);
			return flags >= 0 && fcntl(Native(s), F_SETFL, flags | O_NONBLOCK) == 0;
		}
		bool LastErrorWouldBlock()
		{
			return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS;
		}
#endif

		intptr_t CreateTcpSocket()
		{
			const intptr_t s = static_cast<intptr_t>(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
			if (s == INVALID_SOCK)
				return INVALID_SOCK;

			// Packets are small and latency sensitive.
			int one = 1;
			setsockopt(Native(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
			return s;
		}

		sockaddr_in LoopbackAddress(s32 port)
		{
			sockaddr_in addr = {};
			addr.sin_family = AF_INET;
			addr.sin_port = htons(static_cast<u16>(port));
			addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
			return addr;
		}

		void PutU16(std::vector<u8>& out, u16 value)
		{
			out.push_back(static_cast<u8>(value));
			out.push_back(static_cast<u8>(value >> 8));
		}

		void PutU32(std::vector<u8>& out, u32 value)
		{
			for (int i = 0; i < 4; i++)
				out.push_back(static_cast<u8>(value >> (i * 8)));
		}

		u16 GetU16(const u8* p) { return static_cast<u16>(p[0] | (p[1] << 8)); }
		u32 GetU32(const u8* p) { return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24); }

		bool IsRequestTcode(u32 tcode)
		{
			// write quadlet/block, read quadlet/block, lock request
			return tcode == 0 || tcode == 1 || tcode == 4 || tcode == 5 || tcode == 9;
		}

		void LogPacket(const char* dir, s32 port, const u32* quads, u32 count)
		{
			if (s_packet_log_count >= PACKET_LOG_LIMIT)
				return;
			s_packet_log_count++;
			DevCon.WriteLn("P2P Link: %s port=%d quads=%u: %08x %08x %08x %08x %08x %08x", dir, port, count,
				count > 0 ? quads[0] : 0, count > 1 ? quads[1] : 0, count > 2 ? quads[2] : 0,
				count > 3 ? quads[3] : 0, count > 4 ? quads[4] : 0, count > 5 ? quads[5] : 0);
		}
	} // namespace

	P2PLinkDevice::P2PLinkDevice()
		: m_listen_sock(INVALID_SOCK)
	{
	}

	P2PLinkDevice::~P2PLinkDevice()
	{
		Close();
	}

	bool P2PLinkDevice::Open(FireWireDeviceHost& host)
	{
		m_host = &host;
		m_base_port = std::clamp(Host::GetIntSettingValue(GetConfigSection(), "P2PLink_BasePort", DEFAULT_BASE_PORT), 1024, 65535 - 64);
		m_max_nodes = std::clamp(Host::GetIntSettingValue(GetConfigSection(), "P2PLink_MaxNodes", DEFAULT_MAX_NODES), 2, 63);
		s_packet_log_count = 0;

#ifdef _WIN32
		WSADATA wsa;
		if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
		{
			Console.Error("P2P Link: WSAStartup failed, running without a link.");
			return true;
		}
#endif
		m_net_initialized = true;

		if (!StartListening())
		{
			Console.Error("P2P Link: no free port in %d-%d, running without a link.", m_base_port, m_base_port + m_max_nodes - 1);
			return true;
		}

		Console.WriteLn("P2P Link: listening on 127.0.0.1:%d, looking for other instances on ports %d-%d.", m_my_port,
			m_base_port, m_base_port + m_max_nodes - 1);
		m_known_ready_ports = {m_my_port};
		ConnectToOtherPorts();
		m_last_poll_cycle = m_host->CurrentCycle();
		m_host->ScheduleEvent(POLL_INTERVAL_CYCLES);
		return true;
	}

	void P2PLinkDevice::Close()
	{
		for (const PendingConnect& pc : m_pending)
			CloseSocket(pc.sock);
		m_pending.clear();
		for (const std::unique_ptr<Peer>& peer : m_peers)
			CloseSocket(peer->sock);
		m_peers.clear();
		if (m_listen_sock != INVALID_SOCK)
		{
			CloseSocket(m_listen_sock);
			m_listen_sock = INVALID_SOCK;
		}
		m_my_port = -1;
		m_bus_ports.clear();
		m_known_ready_ports.clear();

#ifdef _WIN32
		if (m_net_initialized)
			WSACleanup();
#endif
		m_net_initialized = false;
		m_host = nullptr;
	}

	bool P2PLinkDevice::StartListening()
	{
		for (s32 port = m_base_port; port < m_base_port + m_max_nodes; port++)
		{
			const intptr_t s = CreateTcpSocket();
			if (s == INVALID_SOCK)
				continue;

#ifndef _WIN32
			// Allows rebinding while an old connection is in TIME_WAIT. On Windows this would allow stealing a port in use.
			int one = 1;
			setsockopt(Native(s), SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
			const sockaddr_in addr = LoopbackAddress(port);
			if (bind(Native(s), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 && listen(Native(s), 16) == 0 &&
				SetNonBlocking(s))
			{
				m_listen_sock = s;
				m_my_port = port;
				return true;
			}
			CloseSocket(s);
		}
		return false;
	}

	void P2PLinkDevice::ConnectToOtherPorts()
	{
		for (s32 port = m_base_port; port < m_base_port + m_max_nodes; port++)
		{
			if (port == m_my_port)
				continue;

			const intptr_t s = CreateTcpSocket();
			if (s == INVALID_SOCK || !SetNonBlocking(s))
			{
				if (s != INVALID_SOCK)
					CloseSocket(s);
				continue;
			}

			const sockaddr_in addr = LoopbackAddress(port);
			if (connect(Native(s), reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == 0 || LastErrorWouldBlock())
				m_pending.push_back({s, port, std::chrono::steady_clock::now()});
			else
				CloseSocket(s);
		}
	}

	void P2PLinkDevice::ServiceEvents()
	{
		if (!m_host || m_listen_sock == INVALID_SOCK)
			return;

		const u64 now = m_host->CurrentCycle();
		if (now - m_last_poll_cycle >= MIN_POLL_GAP_CYCLES)
		{
			m_last_poll_cycle = now;
			Poll();
		}

		if (m_host)
			m_host->ScheduleEvent(POLL_INTERVAL_CYCLES);
	}

	void P2PLinkDevice::Poll()
	{
		fd_set read_set, write_set, except_set;
		FD_ZERO(&read_set);
		FD_ZERO(&write_set);
		FD_ZERO(&except_set);

		intptr_t max_fd = m_listen_sock;
		FD_SET(Native(m_listen_sock), &read_set);
		for (const std::unique_ptr<Peer>& peer : m_peers)
		{
			FD_SET(Native(peer->sock), &read_set);
			if (!peer->tx.empty())
				FD_SET(Native(peer->sock), &write_set);
			max_fd = std::max(max_fd, peer->sock);
		}
		for (const PendingConnect& pc : m_pending)
		{
			FD_SET(Native(pc.sock), &write_set);
			FD_SET(Native(pc.sock), &except_set);
			max_fd = std::max(max_fd, pc.sock);
		}

		timeval tv = {0, 0};
		if (select(static_cast<int>(max_fd + 1), &read_set, &write_set, &except_set, &tv) < 0)
			return;

		FinishPendingConnects(&write_set, &except_set);
		LogTrafficStats();

		if (FD_ISSET(Native(m_listen_sock), &read_set))
			AcceptIncoming();

		for (size_t i = 0; i < m_peers.size(); i++)
		{
			Peer& peer = *m_peers[i];
			if (peer.dead)
				continue;
			if (FD_ISSET(Native(peer.sock), &read_set) && !ReadFromPeer(peer))
				peer.dead = true;
			if (!peer.dead && !peer.tx.empty() && !FlushPeer(peer))
				peer.dead = true;
		}

		RemoveDeadPeers();
		CheckTopologyChanged();
	}

	void P2PLinkDevice::FinishPendingConnects(const void* write_set_ptr, const void* except_set_ptr)
	{
		const fd_set* write_set = static_cast<const fd_set*>(write_set_ptr);
		const fd_set* except_set = static_cast<const fd_set*>(except_set_ptr);
		const auto now = std::chrono::steady_clock::now();

		for (size_t i = 0; i < m_pending.size();)
		{
			const PendingConnect pc = m_pending[i];
			const bool failed = FD_ISSET(Native(pc.sock), except_set);
			const bool writable = FD_ISSET(Native(pc.sock), write_set);
			if (!failed && !writable)
			{
				if (now - pc.started > CONNECT_TIMEOUT)
				{
					CloseSocket(pc.sock);
					m_pending.erase(m_pending.begin() + i);
					continue;
				}
				i++;
				continue;
			}

			m_pending.erase(m_pending.begin() + i);

			int so_error = 0;
			socklen_t len = sizeof(so_error);
			getsockopt(Native(pc.sock), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error), &len);
			if (failed || so_error != 0)
			{
				CloseSocket(pc.sock);
				continue;
			}

			auto peer = std::make_unique<Peer>();
			peer->sock = pc.sock;
			peer->outgoing = true;
			std::vector<u8> hello;
			PutU16(hello, static_cast<u16>(m_my_port));
			PutU16(hello, PROTOCOL_VERSION);
			SendFrame(*peer, FRAME_HELLO, hello.data(), static_cast<u32>(hello.size()));
			m_peers.push_back(std::move(peer));
		}
	}

	void P2PLinkDevice::AcceptIncoming()
	{
		for (;;)
		{
			sockaddr_in addr = {};
			socklen_t len = sizeof(addr);
			const intptr_t s = static_cast<intptr_t>(accept(Native(m_listen_sock), reinterpret_cast<sockaddr*>(&addr), &len));
			if (s == INVALID_SOCK)
				break;

			if (!SetNonBlocking(s))
			{
				CloseSocket(s);
				continue;
			}
			int one = 1;
			setsockopt(Native(s), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));

			auto peer = std::make_unique<Peer>();
			peer->sock = s;
			peer->outgoing = false;
			std::vector<u8> hello;
			PutU16(hello, static_cast<u16>(m_my_port));
			PutU16(hello, PROTOCOL_VERSION);
			SendFrame(*peer, FRAME_HELLO, hello.data(), static_cast<u32>(hello.size()));
			m_peers.push_back(std::move(peer));
		}
	}

	bool P2PLinkDevice::ReadFromPeer(Peer& peer)
	{
		u8 buf[16384];
		for (;;)
		{
			const int n = static_cast<int>(recv(Native(peer.sock), reinterpret_cast<char*>(buf), sizeof(buf), 0));
			if (n > 0)
			{
				peer.rx.insert(peer.rx.end(), buf, buf + n);
				continue;
			}
			if (n == 0)
				return false;
			if (LastErrorWouldBlock())
				break;
			return false;
		}

		// Frames: u32 length (type + payload), u8 type, payload.
		size_t pos = 0;
		while (peer.rx.size() - pos >= 5)
		{
			const u32 length = GetU32(&peer.rx[pos]);
			if (length == 0 || length > MAX_FRAME_SIZE)
				return false;
			if (peer.rx.size() - pos < 4 + length)
				break;

			const u8 type = peer.rx[pos + 4];
			if (!HandleFrame(peer, type, &peer.rx[pos + 5], length - 1))
				return false;
			pos += 4 + length;
		}
		peer.rx.erase(peer.rx.begin(), peer.rx.begin() + pos);
		return true;
	}

	bool P2PLinkDevice::FlushPeer(Peer& peer)
	{
		while (!peer.tx.empty())
		{
			const int n = static_cast<int>(send(Native(peer.sock), reinterpret_cast<const char*>(peer.tx.data()), static_cast<int>(peer.tx.size()), 0));
			if (n > 0)
			{
				peer.tx.erase(peer.tx.begin(), peer.tx.begin() + n);
				continue;
			}
			return LastErrorWouldBlock();
		}
		return true;
	}

	void P2PLinkDevice::SendFrame(Peer& peer, u8 type, const void* data, u32 size)
	{
		PutU32(peer.tx, size + 1);
		peer.tx.push_back(type);
		const u8* bytes = static_cast<const u8*>(data);
		peer.tx.insert(peer.tx.end(), bytes, bytes + size);
	}

	bool P2PLinkDevice::HandleFrame(Peer& peer, u8 type, const u8* data, u32 size)
	{
		switch (type)
		{
			case FRAME_HELLO:
			{
				if (size < 4)
					return false;
				const s32 port = GetU16(data);
				if (port == m_my_port || port < m_base_port || port >= m_base_port + m_max_nodes)
					return false;

				// Two instances starting together can connect to each other twice. Keep the connection opened by the
				// higher port on both sides so they agree on which one survives.
				for (const std::unique_ptr<Peer>& other : m_peers)
				{
					if (other.get() == &peer || other->dead || other->port != port)
						continue;
					const bool keep_new = (peer.outgoing ? m_my_port : port) > (other->outgoing ? m_my_port : port);
					if (!keep_new)
						return false;
					other->dead = true;
					other->port = -1; // Duplicate of a live connection, do not report it as a disconnect.
					break;
				}

				peer.port = port;
				Console.WriteLn("P2P Link: connected to instance on port %d.", port);
				return true;
			}

			case FRAME_PACKET:
			{
				if (peer.port < 0 || size < 8 || (size % 4) != 0)
					return true;
				std::vector<u32> quads(size / 4);
				for (size_t i = 0; i < quads.size(); i++)
					quads[i] = GetU32(data + i * 4);
				peer.rx_packets++;
				LogPacket("rx", peer.port, quads.data(), static_cast<u32>(quads.size()));
				if (m_host)
					m_host->ReceiveAsyncPacket(quads.data(), static_cast<u32>(quads.size()));
				return true;
			}

			case FRAME_BUS_RESET:
			{
				DevCon.WriteLn("P2P Link: bus reset from port %d.", peer.port);
				if (m_host)
					m_host->RequestBusReset();
				return true;
			}

			default:
				return true;
		}
	}

	void P2PLinkDevice::RemoveDeadPeers()
	{
		for (size_t i = 0; i < m_peers.size();)
		{
			if (!m_peers[i]->dead)
			{
				i++;
				continue;
			}
			if (m_peers[i]->port >= 0)
				Console.WriteLn("P2P Link: instance on port %d disconnected.", m_peers[i]->port);
			CloseSocket(m_peers[i]->sock);
			m_peers.erase(m_peers.begin() + i);
		}
	}

	std::vector<s32> P2PLinkDevice::GetReadyPorts() const
	{
		std::vector<s32> ports;
		if (m_my_port >= 0)
			ports.push_back(m_my_port);
		for (const std::unique_ptr<Peer>& peer : m_peers)
		{
			if (!peer->dead && peer->port >= 0 && std::find(ports.begin(), ports.end(), peer->port) == ports.end())
				ports.push_back(peer->port);
		}
		std::sort(ports.begin(), ports.end());
		return ports;
	}

	P2PLinkDevice::Peer* P2PLinkDevice::FindReadyPeer(s32 port)
	{
		for (const std::unique_ptr<Peer>& peer : m_peers)
		{
			if (!peer->dead && peer->port == port)
				return peer.get();
		}
		return nullptr;
	}

	void P2PLinkDevice::CheckTopologyChanged()
	{
		std::vector<s32> ports = GetReadyPorts();
		if (ports == m_known_ready_ports)
			return;

		m_known_ready_ports = std::move(ports);
		Console.WriteLn("P2P Link: %zu node(s) on the bus, resetting it.", m_known_ready_ports.size());
		if (m_host)
			m_host->RequestBusReset();
	}

	bool P2PLinkDevice::GetBusTopology(BusTopology* topology) const
	{
		m_bus_ports = GetReadyPorts();
		if (m_bus_ports.empty())
		{
			topology->node_count = 1;
			topology->local_phy_id = 0;
			return true;
		}

		topology->node_count = static_cast<u32>(m_bus_ports.size());
		topology->local_phy_id = static_cast<u32>(std::find(m_bus_ports.begin(), m_bus_ports.end(), m_my_port) - m_bus_ports.begin());
		return true;
	}

	bool P2PLinkDevice::TransmitAsyncPacket(const u32* quads, u32 quad_count, u32* ack)
	{
		const u32 tcode = (quads[0] >> 4) & 0xf;
		if (tcode == TCODE_PHY_PACKET || quad_count < 2)
		{
			// PHY packets (config, link-on) are not acknowledged and do not need to reach the other instances.
			*ack = ACK_COMPLETE;
			return true;
		}

		const u32 local_phy = static_cast<u32>(std::find(m_bus_ports.begin(), m_bus_ports.end(), m_my_port) - m_bus_ports.begin());
		const u32 dest_phy = (quads[1] >> 16) & 0x3f;

		// Convert to the layout the receiving controller exposes in its UBUF RX FIFO: the second quad carries the
		// source node id instead of the destination. The rest of the packet is passed through unchanged, both ends
		// are the same controller so the payload byte order already matches.
		std::vector<u8> frame;
		frame.reserve(quad_count * 4);
		const u32 speed = (quads[0] >> 16) & 0x7;
		const u32 rx0 = (LOCAL_BUS_ID << 22) | (speed << 16) | (quads[0] & 0xffff);
		const u32 rx1 = (((LOCAL_BUS_ID << 6) | local_phy) << 16) | (quads[1] & 0xffff);
		PutU32(frame, rx0);
		PutU32(frame, rx1);
		for (u32 i = 2; i < quad_count; i++)
			PutU32(frame, quads[i]);

		if (dest_phy == BROADCAST_PHY_ID)
		{
			for (const std::unique_ptr<Peer>& peer : m_peers)
			{
				if (!peer->dead && peer->port >= 0)
				{
					SendFrame(*peer, FRAME_PACKET, frame.data(), static_cast<u32>(frame.size()));
					peer->tx_packets++;
				}
			}
			LogPacket("tx broadcast", -1, quads, quad_count);
			*ack = ACK_COMPLETE;
			return true;
		}

		Peer* peer = (dest_phy < m_bus_ports.size() && m_bus_ports[dest_phy] != m_my_port) ? FindReadyPeer(m_bus_ports[dest_phy]) : nullptr;
		if (!peer)
		{
			// Nobody answers at that node: no ack, the driver sees a missing acknowledge.
			LogPacket("tx no node", -1, quads, quad_count);
			*ack = 0;
			return true;
		}

		SendFrame(*peer, FRAME_PACKET, frame.data(), static_cast<u32>(frame.size()));
		peer->tx_packets++;
		LogPacket("tx", peer->port, quads, quad_count);
		*ack = IsRequestTcode(tcode) ? ACK_PENDING : ACK_COMPLETE;
		return true;
	}

	void P2PLinkDevice::LogTrafficStats()
	{
		// The per-packet log stops after PACKET_LOG_LIMIT lines; this keeps the traffic visible for longer sessions.
		const auto now = std::chrono::steady_clock::now();
		if (now - m_last_stats_time < std::chrono::seconds(10))
			return;
		m_last_stats_time = now;
		for (const std::unique_ptr<Peer>& peer : m_peers)
		{
			if (peer->dead || peer->port < 0)
				continue;
			DevCon.WriteLn("P2P Link: port=%d: %u packets sent, %u received in the last 10s, %zu bytes queued to send.",
				peer->port, peer->tx_packets, peer->rx_packets, peer->tx.size());
			peer->tx_packets = 0;
			peer->rx_packets = 0;
		}
	}

	void P2PLinkDevice::LocalBusResetRequested()
	{
		for (const std::unique_ptr<Peer>& peer : m_peers)
		{
			if (!peer->dead && peer->port >= 0)
				SendFrame(*peer, FRAME_BUS_RESET, nullptr, 0);
		}
	}

	bool P2PLinkDevice::ReadQuadlet(u64 offset, u32* value)
	{
		return false;
	}

	bool P2PLinkDevice::Write(u64 offset, const u32* payload, u32 payload_quads)
	{
		return false;
	}

	const char* P2PLinkDeviceProxy::Name() const
	{
		return "P2P Link";
	}

	const char* P2PLinkDeviceProxy::TypeName() const
	{
		return P2P_TYPE_NAME;
	}

	const char* P2PLinkDeviceProxy::IconName() const
	{
		return "p2p-link-line";
	}

	std::unique_ptr<FireWireDevice> P2PLinkDeviceProxy::CreateDevice() const
	{
		return std::make_unique<P2PLinkDevice>();
	}

	std::span<const SettingInfo> P2PLinkDeviceProxy::Settings() const
	{
		static constexpr const SettingInfo settings[] = {
			{
				.type = SettingInfo::Type::Integer,
				.name = "BasePort",
				.display_name = TRANSLATE_NOOP("FireWire", "Base Port"),
				.description = TRANSLATE_NOOP("FireWire", "First local TCP port used by the link. Every instance takes the first free port from here on."),
				.default_value = "2101",
				.min_value = "1024",
				.max_value = "65000",
				.step_value = "1",
			},
			{
				.type = SettingInfo::Type::Integer,
				.name = "MaxNodes",
				.display_name = TRANSLATE_NOOP("FireWire", "Maximum Consoles"),
				.description = TRANSLATE_NOOP("FireWire", "How many instances can join the link, one port each."),
				.default_value = "6",
				.min_value = "2",
				.max_value = "63",
				.step_value = "1",
			},
		};
		return settings;
	}

	bool P2PLinkDeviceProxy::Freeze(FireWireDevice* dev, StateWrapper& sw) const
	{
		return true;
	}
} // namespace FireWire::Devices
