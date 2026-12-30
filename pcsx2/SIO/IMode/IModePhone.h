// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "SIO/IMode/IModeHttp.h"
#include "SIO/IMode/IModeLink.h"
#include "SIO/IMode/IModeTransport.h"

#include "common/Pcsx2Defs.h"

#include <deque>
#include <span>
#include <vector>

// The mobile phone behind the i-mode adaptor. Speaks the phone's message protocol (login, gateway connection, keep
// alive) and owns the layers which carry the HTTP traffic while the gateway is connected.
namespace IMode
{
	class Phone
	{
	public:
		Phone();
		~Phone();

		/// Powers the phone interface down and drops everything.
		void Reset();

		/// Wakes the phone interface up, it reports back with a message a moment later.
		void WakeUp();

		bool IsAwake() const { return m_awake; }
		bool IsGatewayConnected() const { return m_gateway_connected; }

		/// Clears the message queues, without affecting connections.
		void ClearReceiveQueue();
		void ClearSendQueue();

		/// Exchanges message bytes with the PS2.
		void ReceiveMessageBytes(std::span<const u8> data);
		size_t ReadMessageBytes(std::span<u8> buffer);

		/// Exchanges the 80h byte blocks of the link layer.
		void ReceiveBlock(std::span<const u8, Link::BLOCK_SIZE> block);
		Link::Block TransmitBlock();

		/// Advances timers and transfers. Call once per polling command.
		void Tick();

	private:
		void HandleMessage();
		void QueueMessage(std::initializer_list<u8> message);

		bool m_awake = false;
		bool m_gateway_connected = false;
		u32 m_wake_up_delay = 0;
		std::vector<u8> m_rx_message;
		std::deque<u8> m_tx_queue;

		HttpGateway m_http;
		Link m_link;
		Transport m_transport;
	};
} // namespace IMode
