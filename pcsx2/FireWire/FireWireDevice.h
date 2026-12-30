// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

namespace FireWire
{
	constexpr u64 CROM_BASE = 0xffff'f000'0400;

	class FireWireDeviceHost
	{
	public:
		virtual ~FireWireDeviceHost();

		virtual u64 CurrentCycle() const = 0;
		virtual void ScheduleEvent(u64 cycles) = 0;
		virtual void ClearEvent() = 0;

		virtual bool ReadIopMemory(u32 address, void* data, u32 size) = 0;
		virtual bool WriteIopMemory(u32 address, const void* data, u32 size) = 0;

		virtual void QueueRemoteAsyncWriteQuad(u32 offset_high, u32 offset_low, u32 payload) = 0;
		virtual void QueueRemoteAsyncWriteBlock(u32 offset_high, u32 offset_low, const u32* payload, u32 payload_quads) = 0;
		virtual void QueueRemoteAsyncWriteBytes(u32 offset_high, u32 offset_low, const u8* payload, u32 byte_count) = 0;
		virtual void FlushPendingRemoteWrites() = 0;

		// Used by devices that emulate a whole bus segment (P2P link).
		// Delivers a packet received from another node, in the layout the driver reads from the UBUF RX FIFO
		// (without the trailer quad, the host appends it).
		virtual void ReceiveAsyncPacket(const u32* quads, u32 quad_count) = 0;
		// Starts a local bus reset (self-ID phase) because the bus topology changed or a remote node reset the bus.
		virtual void RequestBusReset() = 0;
	};

	// Describes the nodes on the bus when a device provides the whole topology instead of a single remote node.
	struct BusTopology
	{
		u32 node_count = 0; // Including the local PS2.
		u32 local_phy_id = 0;
	};

	class FireWireDevice
	{
	public:
		virtual ~FireWireDevice();

		virtual bool Open(FireWireDeviceHost& host) = 0;
		virtual void Close() = 0;
		virtual void Reset();
		virtual void BusReset();
		virtual bool ReadQuadlet(u64 offset, u32* value) = 0;
		virtual bool Write(u64 offset, const u32* payload, u32 payload_quads) = 0;
		virtual void ServiceEvents();
		virtual void MixAudio(s32* left, s32* right);

		// Bus-level devices (P2P link). The defaults describe a single remote node handled through ReadQuadlet/Write.
		virtual bool GetBusTopology(BusTopology* topology) const;
		// Sends a packet written by the driver into the UBUF TX FIFO. Returns false if the device does not route packets,
		// otherwise sets the IEEE1394 ack code (0 = no ack, 1 = complete, 2 = pending).
		virtual bool TransmitAsyncPacket(const u32* quads, u32 quad_count, u32* ack);
		// The local driver started a bus reset through the PHY registers.
		virtual void LocalBusResetRequested();
	};
} // namespace FireWire
