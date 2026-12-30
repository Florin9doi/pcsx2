// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "FireWire/deviceproxy.h"

#include <chrono>
#include <memory>
#include <vector>

namespace FireWire::Devices
{
	// Networked i.LINK bus shared by several PCSX2 instances on the same machine, like consoles plugged into a hub.
	//
	// Every instance binds the first free TCP port in [BasePort, BasePort + MaxNodes) on 127.0.0.1, connects to all
	// other ports in that range and exchanges a HELLO with its listening port, so the instances end up fully meshed.
	// The PHY id of each node is its rank in the sorted list of listening ports, which every instance computes the same
	// way. Asynchronous packets written by the driver are forwarded to the instance that owns the destination node,
	// and topology changes or driver-initiated bus resets trigger a bus reset on every instance.
	class P2PLinkDevice final : public FireWire::FireWireDevice
	{
	public:
		P2PLinkDevice();
		~P2PLinkDevice() override;

		bool Open(FireWireDeviceHost& host) override;
		void Close() override;
		bool ReadQuadlet(u64 offset, u32* value) override;
		bool Write(u64 offset, const u32* payload, u32 payload_quads) override;
		void ServiceEvents() override;

		bool GetBusTopology(BusTopology* topology) const override;
		bool TransmitAsyncPacket(const u32* quads, u32 quad_count, u32* ack) override;
		void LocalBusResetRequested() override;

	private:
		using SocketHandle = intptr_t;

		struct Peer
		{
			SocketHandle sock;
			s32 port = -1; // Listening port of the peer, known after its HELLO.
			bool outgoing = false;
			bool dead = false; // Closed at the end of the current poll, so indices stay valid while iterating.
			std::vector<u8> rx;
			std::vector<u8> tx;
			u32 tx_packets = 0; // Since the last traffic stats line.
			u32 rx_packets = 0;
		};

		struct PendingConnect
		{
			SocketHandle sock;
			s32 port;
			std::chrono::steady_clock::time_point started;
		};

		bool StartListening();
		void ConnectToOtherPorts();
		void Poll();
		void AcceptIncoming();
		void FinishPendingConnects(const void* write_set, const void* except_set);
		bool ReadFromPeer(Peer& peer);
		bool FlushPeer(Peer& peer);
		bool HandleFrame(Peer& peer, u8 type, const u8* data, u32 size);
		void SendFrame(Peer& peer, u8 type, const void* data, u32 size);
		void RemoveDeadPeers();
		void CheckTopologyChanged();
		std::vector<s32> GetReadyPorts() const;
		Peer* FindReadyPeer(s32 port);
		void LogTrafficStats();

		FireWireDeviceHost* m_host = nullptr;
		bool m_net_initialized = false;
		SocketHandle m_listen_sock;
		s32 m_base_port = 0;
		s32 m_max_nodes = 0;
		s32 m_my_port = -1;
		u64 m_last_poll_cycle = 0;

		std::vector<std::unique_ptr<Peer>> m_peers;
		std::vector<PendingConnect> m_pending;

		// Ports in PHY id order, as last reported to the controller in GetBusTopology (one bus reset ago).
		mutable std::vector<s32> m_bus_ports;
		std::vector<s32> m_known_ready_ports;
		std::chrono::steady_clock::time_point m_last_stats_time;
	};

	class P2PLinkDeviceProxy final : public FireWireDeviceProxy
	{
	public:
		const char* Name() const override;
		const char* TypeName() const override;
		const char* IconName() const override;
		std::unique_ptr<FireWireDevice> CreateDevice() const override;
		std::span<const SettingInfo> Settings() const override;
		bool Freeze(FireWireDevice* dev, StateWrapper& sw) const override;
	};
} // namespace FireWire::Devices
