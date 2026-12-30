// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <array>
#include <deque>
#include <functional>
#include <span>
#include <vector>

// Link layer of the i-mode adaptor: the 80h byte blocks of command 14h, and the frames they carry.
//
// The frames are LAPB (X.25 layer 2): modulo 8 I/RR/RNR/REJ/SABM/DISC/UA/DM frames with the X.25 FCS. Checked against
// the driver of Check-i-TV (IMODEMAN.IRX, "Access TLm"). The PS2 is the DTE, this class is the DCE (phone) side.
namespace IMode
{
	class Link
	{
	public:
		static constexpr size_t BLOCK_SIZE = 0x80;
		static constexpr size_t MAX_FRAGMENT_SIZE = 0x58;

		using Block = std::array<u8, BLOCK_SIZE>;
		using PacketCallback = std::function<void(std::span<const u8> packet)>;
		using DownCallback = std::function<void()>;

		Link(PacketCallback on_packet, DownCallback on_down);

		void Reset();
		bool IsUp() const { return m_up; }

		/// Handles a block sent by the PS2.
		void ReceiveBlock(std::span<const u8, BLOCK_SIZE> block);

		/// Returns the next block for the PS2. Also drives the retransmission timer, so call it once per exchange.
		Block TransmitBlock();

		/// Queues a transport layer packet.
		void SendPacket(std::span<const u8> packet);

		/// X.25 FCS: CRC16-CCITT, reflected, init FFFFh, result inverted.
		static u16 CalculateFCS(std::span<const u8> data);

	private:
		void HandleFrame(std::span<const u8> frame);
		void HandleInformation(std::span<const u8> frame);
		void Acknowledge(u8 nr);
		void Disconnect();
		void SendControl(u8 address, u8 control);
		void SendFrame(std::vector<u8> frame);
		void PumpPackets();
		void Retransmit();

		PacketCallback m_on_packet;
		DownCallback m_on_down;

		bool m_up = false;
		bool m_peer_busy = false; // RNR received
		bool m_adaptor_hold = false; // busy flag in the last block from the PS2
		bool m_reject_sent = false;
		u8 m_vs = 0; // next sequence number to send
		u8 m_va = 0; // oldest unacknowledged sequence number
		u8 m_vr = 0; // next sequence number expected
		u32 m_ack_timer = 0;

		std::deque<std::vector<u8>> m_packets; // not sent yet
		std::deque<std::vector<u8>> m_unacked; // sent, m_va is at the front
		std::deque<std::vector<u8>> m_frames; // frames waiting to be fragmented, with FCS
		size_t m_frame_pos = 0;
		std::vector<u8> m_rx_frame;
	};
} // namespace IMode
