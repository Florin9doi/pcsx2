// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <array>
#include <functional>
#include <span>
#include <vector>

// Transport layer of the i-mode adaptor (TLP), the phone/gateway side. Carries one byte stream in each direction over
// the packets of the link layer. Only the normal communication mode (1) is implemented, where one segment is
// acknowledged at a time. That is the only mode seen in games so far.
namespace IMode
{
	class Transport
	{
	public:
		using SendCallback = std::function<void(std::span<const u8> packet)>;
		using OpenCallback = std::function<void()>;
		using DataCallback = std::function<void(std::span<const u8> data)>;
		using CloseCallback = std::function<void()>;

		struct Callbacks
		{
			SendCallback send; ///< Passes a packet to the link layer.
			OpenCallback open; ///< The PS2 opened a connection.
			DataCallback data; ///< The PS2 sent stream data.
			CloseCallback close; ///< The PS2 closed the connection.
		};

		explicit Transport(Callbacks callbacks);

		void Reset();
		bool IsOpen() const { return m_state != State::Closed; }

		void ReceivePacket(std::span<const u8> packet);

		/// Accepts the connection, if that did not happen yet. Has to be called if the PS2 should send more data before
		/// there is a response.
		void Accept();

		/// Sends the response and closes the connection afterwards.
		void SendResponse(std::vector<u8> data);

		/// Rejects or closes the connection without a response, the driver reports an error to the game.
		void Abort();

		/// Drives the retransmission timer. Call once per block exchange.
		void Tick();

		/// Ones' complement sum of big endian words, like the IP checksum. Zero for a valid packet.
		static u16 CalculateChecksum(std::span<const u8> data);

	private:
		enum class State
		{
			Closed,
			Connecting, // the connect request is not answered yet
			Open,
			Closing, // waiting for the acknowledgement of our disconnect request
		};

		void HandleConnect(std::span<const u8> packet);
		void HandleSegment(std::span<const u8> packet, size_t logic_offset);
		void HandleRequestedSegment(u8 segment);
		void SendNextSegment();
		void SendSegment();
		void SendDisconnect(u8 type);
		void Close(u8 reason);
		void SendSegmentRequest();
		void Send(std::vector<u8> packet);

		Callbacks m_callbacks;

		State m_state = State::Closed;
		u8 m_connection = 0;
		u8 m_rx_segment = 0; // next segment expected from the PS2
		u8 m_tx_segment = 0; // segment that is being sent
		size_t m_max_segment_size = 0;
		std::vector<u8> m_connect_ack;
		std::vector<u8> m_response;
		size_t m_response_pos = 0;
		size_t m_segment_size = 0; // size of the unacknowledged segment, zero if there is none
		bool m_has_response = false;
		u8 m_disconnect_reason = 0;
		u32 m_timer = 0;
	};
} // namespace IMode
