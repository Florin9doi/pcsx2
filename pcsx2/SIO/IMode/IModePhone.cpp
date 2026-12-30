// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/IMode/IModePhone.h"

#include "common/Console.h"

// In polls. The driver clears its queues right after waking the phone up, so the notification must not come at once.
static constexpr u32 WAKE_UP_DELAY = 30;

// Reported to the driver with every gateway ping. Zero is treated as "out of range".
static constexpr u8 SIGNAL_STRENGTH = 3;

static constexpr u8 COMMAND_PING = 0x8e;
static constexpr u8 COMMAND_LOGIN = 0x85;
static constexpr u8 COMMAND_GATEWAY = 0xf2;

// Returns the length of a message from the PS2. Zero if it is not known yet, or if the message is not known at all.
static size_t GetMessageLength(std::span<const u8> message)
{
	switch (message[0])
	{
		case COMMAND_PING:
			return 1;

		case COMMAND_GATEWAY:
			return 9;

		case COMMAND_LOGIN:
			if (message.size() < 3)
				return 0;
			switch (message[2])
			{
				case 0x01: // start
					return 17;
				case 0x04: // answer to the challenge
					return 12;
				case 0x05: // done
					return 4;
				case 0x06: // logout
					return 3;
				default:
					return 0;
			}

		default:
			return 0;
	}
}

IMode::Phone::Phone()
	: m_link([this](std::span<const u8> packet) { m_transport.ReceivePacket(packet); },
		  [this]() {
			  m_transport.Reset();
			  m_http.Reset();
		  })
	, m_transport({
		  [this](std::span<const u8> packet) { m_link.SendPacket(packet); },
		  [this]() { m_http.Reset(); },
		  [this](std::span<const u8> data) {
			  m_http.Receive(data);
			  if (!m_http.IsStarted())
				  m_transport.Accept();
		  },
		  [this]() { m_http.Reset(); },
	  })
{
}

IMode::Phone::~Phone() = default;

void IMode::Phone::Reset()
{
	m_awake = false;
	m_gateway_connected = false;
	m_wake_up_delay = 0;
	m_rx_message.clear();
	m_tx_queue.clear();
	m_link.Reset();
	m_transport.Reset();
	m_http.Reset();
}

void IMode::Phone::WakeUp()
{
	// The driver repeats the command when it connects to the gateway. Reporting a wake up again would make it believe
	// that the phone was restarted.
	if (m_awake)
		return;

	m_awake = true;
	m_wake_up_delay = WAKE_UP_DELAY;
}

void IMode::Phone::ClearReceiveQueue()
{
	m_tx_queue.clear();
}

void IMode::Phone::ClearSendQueue()
{
	m_rx_message.clear();
}

void IMode::Phone::ReceiveMessageBytes(std::span<const u8> data)
{
	for (const u8 value : data)
	{
		// Parameters are 4 bit wide, so anything else starts a new message.
		if (value & 0xf0)
		{
			if (!m_rx_message.empty())
				DevCon.Warning("i-mode: Ignoring an unknown message starting with %02X.", m_rx_message[0]);
			m_rx_message.clear();
		}
		else if (m_rx_message.empty())
		{
			continue;
		}

		m_rx_message.push_back(value);
		if (GetMessageLength(m_rx_message) == m_rx_message.size())
		{
			HandleMessage();
			m_rx_message.clear();
		}
	}
}

size_t IMode::Phone::ReadMessageBytes(std::span<u8> buffer)
{
	size_t count = 0;
	while (count < buffer.size() && !m_tx_queue.empty())
	{
		buffer[count++] = m_tx_queue.front();
		m_tx_queue.pop_front();
	}
	return count;
}

void IMode::Phone::ReceiveBlock(std::span<const u8, Link::BLOCK_SIZE> block)
{
	m_link.ReceiveBlock(block);
}

IMode::Link::Block IMode::Phone::TransmitBlock()
{
	return m_link.TransmitBlock();
}

void IMode::Phone::Tick()
{
	if (m_wake_up_delay > 0 && --m_wake_up_delay == 0)
		QueueMessage({0x38, 0x02});

	if (std::optional<std::vector<u8>> response = m_http.Poll())
	{
		if (response->empty())
			m_transport.Abort();
		else
			m_transport.SendResponse(std::move(response.value()));
	}
	m_transport.Tick();
}

void IMode::Phone::HandleMessage()
{
	const std::vector<u8>& message = m_rx_message;
	switch (message[0])
	{
		case COMMAND_PING:
			QueueMessage({0xaa});
			break;

		case COMMAND_LOGIN:
			switch (message[2])
			{
				case 0x01:
					// Our challenge, followed by our answer to the challenge of the PS2. The driver of Check-i-TV uses
					// the challenge for its own answer but never checks ours, so there is no need to calculate one.
					// Needs proper testing with other games.
					DevCon.WriteLn("i-mode: Login.");
					QueueMessage({0x85, 0x01, 0x04, 0x00, 0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x0, 0x8, 0x0, 0x0, 0x0,
						0x0, 0x0, 0x0, 0x0, 0x0});
					break;
				case 0x04:
					QueueMessage({0x85, 0x01, 0x02, 0x00, 0x00, 0x00});
					break;
				case 0x06:
					DevCon.WriteLn("i-mode: Logout.");
					QueueMessage({0x85, 0x01, 0x07});
					break;
			}
			break;

		case COMMAND_GATEWAY:
			// Replies: F2 00 02 xx type LH LL xx code[3] data[L]
			switch (message[4])
			{
				case 0x08:
					DevCon.WriteLn("i-mode: Connecting to the gateway.");
					m_gateway_connected = true;
					m_link.Reset();
					m_transport.Reset();
					m_http.Reset();
					QueueMessage({0xf2, 0x00, 0x02, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00});
					break;
				case 0x00:
					DevCon.WriteLn("i-mode: Disconnecting from the gateway.");
					m_gateway_connected = false;
					m_link.Reset();
					m_transport.Reset();
					m_http.Reset();
					QueueMessage({0xf2, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00});
					break;
				case 0x01:
					QueueMessage({0xf2, 0x00, 0x02, 0x00, 0x01, 0x00, 0x01, 0x00, SIGNAL_STRENGTH});
					break;
				default:
					DevCon.Warning("i-mode: Unknown gateway command %02X.", message[4]);
					break;
			}
			break;
	}
}

void IMode::Phone::QueueMessage(std::initializer_list<u8> message)
{
	m_tx_queue.insert(m_tx_queue.end(), message.begin(), message.end());
}
