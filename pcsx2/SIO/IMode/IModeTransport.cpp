// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/IMode/IModeTransport.h"

#include "common/Console.h"

#include <algorithm>

static constexpr u8 TYPE_CONNECT_REQ = 0x10;
static constexpr u8 TYPE_CONNECT_ACK = 0x11;
static constexpr u8 TYPE_CONNECT_REJECT = 0x12;
static constexpr u8 TYPE_DISCONNECT_REQ = 0x20;
static constexpr u8 TYPE_DISCONNECT_ACK = 0x21;
static constexpr u8 TYPE_DATA = 0x30;
static constexpr u8 TYPE_SEGMENT_REQUEST = 0x31; // "DATA_EOF" in psx-spx, works like an acknowledgement
static constexpr u8 TYPE_INFO_ACK = 0x41;

// Bits of the "logic state" byte, they tell which optional fields follow.
static constexpr u8 LOGIC_TRANSMIT_SEGMENT = 0x01;
static constexpr u8 LOGIC_REQUESTED_SEGMENT = 0x02;
static constexpr u8 LOGIC_REQUEST_VALID = 0x04; // the driver only looks at the requested segment if this is set too
static constexpr u8 LOGIC_OPERATOR_INFO = 0x08;

static constexpr u8 SERVICE_HTTP = 0x0a;
static constexpr u8 MODE_NORMAL = 0x01;
static constexpr u8 REASON_NORMAL = 0x00;
// The meaning of the other reasons (up to 8) is not known, the driver reports the same error for all of them.
static constexpr u8 REASON_FAILED = 0x01;
static constexpr u8 REASON_REJECTED = 0x01; // needs proper testing

static constexpr u8 SEGMENT_MASK = 0x3f;
static constexpr u8 SEGMENT_FLAGS = 0xc0; // first and last, always both in normal mode

static constexpr size_t COMM_PARAMS_SIZE = 7;
static constexpr size_t MAX_SEGMENT_SIZE = 1400;

// The driver silently drops segments while its receive buffer is full, so they have to be repeated.
static constexpr u32 RETRANSMIT_TIMEOUT = 120;

IMode::Transport::Transport(Callbacks callbacks)
	: m_callbacks(std::move(callbacks))
{
}

void IMode::Transport::Reset()
{
	m_state = State::Closed;
	m_rx_segment = 0;
	m_tx_segment = 0;
	m_connect_ack.clear();
	m_response.clear();
	m_response_pos = 0;
	m_segment_size = 0;
	m_has_response = false;
	m_disconnect_reason = REASON_NORMAL;
	m_timer = 0;
}

u16 IMode::Transport::CalculateChecksum(std::span<const u8> data)
{
	u32 sum = 0;
	for (size_t i = 0; i < data.size(); i++)
	{
		sum += (i & 1) ? data[i] : (data[i] << 8);
		sum = (sum & 0xffff) + (sum >> 16);
	}
	return static_cast<u16>(~sum);
}

void IMode::Transport::ReceivePacket(std::span<const u8> packet)
{
	if (packet.size() < 4 || CalculateChecksum(packet) != 0)
	{
		Console.Warning("i-mode: Dropping a transport packet with a bad checksum.");
		return;
	}

	const u8 type = packet[2];
	if (type == TYPE_CONNECT_REQ)
	{
		HandleConnect(packet);
		return;
	}
	if (type == TYPE_INFO_ACK)
		return;

	if ((packet[3] & 0x7f) != m_connection || m_state == State::Closed)
	{
		// Let the driver finish connections we no longer know about.
		if (type == TYPE_DISCONNECT_REQ)
			Send({TYPE_DISCONNECT_ACK, static_cast<u8>(packet[3] & 0x7f), REASON_NORMAL, 0});
		return;
	}

	switch (type)
	{
		case TYPE_DATA:
			if (packet.size() > 4)
				HandleSegment(packet, 4);
			break;

		case TYPE_SEGMENT_REQUEST:
			if (packet.size() > 4)
				HandleRequestedSegment(packet[4] & SEGMENT_MASK);
			break;

		case TYPE_DISCONNECT_REQ:
			SendDisconnect(TYPE_DISCONNECT_ACK);
			Reset();
			m_callbacks.close();
			break;

		case TYPE_DISCONNECT_ACK:
			Reset();
			m_callbacks.close();
			break;

		default:
			Console.Warning("i-mode: Unknown transport packet type %02X.", type);
			break;
	}
}

void IMode::Transport::HandleConnect(std::span<const u8> packet)
{
	static constexpr size_t LOGIC_OFFSET = 13;
	if (packet.size() <= LOGIC_OFFSET)
		return;

	const u8 connection = packet[4] & 0x7f;
	if (m_state != State::Closed)
	{
		// The driver is still waiting for the reply.
		if (connection == m_connection && m_state == State::Connecting)
			return;

		// A repeated request means that our reply got lost.
		if (connection == m_connection && m_state == State::Open)
		{
			HandleSegment(packet, LOGIC_OFFSET);
			return;
		}
		Reset();
		m_callbacks.close();
	}

	const std::span<const u8> params = packet.subspan(6, COMM_PARAMS_SIZE);
	const u8 mode = packet[5] & 3;
	if (packet[3] != SERVICE_HTTP || mode != MODE_NORMAL || params[2] == 0)
	{
		Console.Warning("i-mode: Rejecting a connection (service %02X, mode %u).", packet[3], mode);
		Send({TYPE_CONNECT_REJECT, connection, REASON_REJECTED});
		return;
	}

	m_state = State::Connecting;
	m_connection = connection;
	m_max_segment_size = std::min<size_t>(params[2] * 10, MAX_SEGMENT_SIZE);
	m_callbacks.open();

	// The reply repeats the parameters, which accepts them.
	m_connect_ack = {TYPE_CONNECT_ACK, connection, packet[5]};
	m_connect_ack.insert(m_connect_ack.end(), params.begin(), params.end());

	// Take the first segment number from the request and deliver the data that came with it. The reply has to wait until
	// the server was reached, because Gallop Racer 5 only handles errors before the connection is accepted. The driver
	// gives up by itself after 20 to 30 seconds.
	size_t pos = LOGIC_OFFSET + 1;
	const u8 logic = packet[LOGIC_OFFSET];
	pos += (logic & LOGIC_OPERATOR_INFO) ? 2 : 0;
	pos += (logic & LOGIC_REQUESTED_SEGMENT) ? 1 : 0;
	if ((logic & LOGIC_TRANSMIT_SEGMENT) && pos < packet.size())
	{
		m_rx_segment = packet[pos] & SEGMENT_MASK;
		HandleSegment(packet, LOGIC_OFFSET);
	}
	else
	{
		Accept();
	}
}

void IMode::Transport::Accept()
{
	if (m_state != State::Connecting)
		return;

	m_state = State::Open;
	m_timer = 0;
	m_connect_ack.push_back(LOGIC_REQUESTED_SEGMENT | LOGIC_REQUEST_VALID);
	m_connect_ack.push_back(m_rx_segment);
	Send(std::move(m_connect_ack));
	m_connect_ack.clear();
}

void IMode::Transport::HandleSegment(std::span<const u8> packet, size_t logic_offset)
{
	const u8 logic = packet[logic_offset];
	size_t pos = logic_offset + 1;
	if (logic & LOGIC_OPERATOR_INFO)
		pos += 2;
	if (logic & LOGIC_REQUESTED_SEGMENT)
	{
		if (pos >= packet.size())
			return;
		if (logic & LOGIC_REQUEST_VALID)
			HandleRequestedSegment(packet[pos] & SEGMENT_MASK);
		pos++;
	}

	if (!(logic & LOGIC_TRANSMIT_SEGMENT) || pos + 3 > packet.size())
		return;

	const u8 segment = packet[pos] & SEGMENT_MASK;
	const size_t length = (packet[pos + 1] << 8) | packet[pos + 2];
	pos += 3;
	if (pos + length > packet.size())
	{
		Console.Warning("i-mode: Dropping a truncated segment.");
		return;
	}

	const bool expected = (segment == m_rx_segment);
	if (expected)
		m_rx_segment = (m_rx_segment + 1) & SEGMENT_MASK;

	// The first segment is acknowledged by the connect reply. Repeated segments are acknowledged again.
	if (m_state == State::Open)
		SendSegmentRequest();
	if (expected)
		m_callbacks.data(packet.subspan(pos, length));
}

void IMode::Transport::HandleRequestedSegment(u8 segment)
{
	if (m_state != State::Open || m_segment_size == 0 || segment != ((m_tx_segment + 1) & SEGMENT_MASK))
		return;

	m_response_pos += m_segment_size;
	m_segment_size = 0;
	m_tx_segment = segment;
	SendNextSegment();
}

void IMode::Transport::SendResponse(std::vector<u8> data)
{
	Accept();
	if (m_state != State::Open || m_has_response)
		return;

	m_response = std::move(data);
	m_response_pos = 0;
	m_has_response = true;
	SendNextSegment();
}

void IMode::Transport::SendNextSegment()
{
	m_timer = 0;
	m_segment_size = std::min(m_response.size() - m_response_pos, m_max_segment_size);
	if (m_segment_size > 0)
	{
		SendSegment();
		return;
	}

	Close(REASON_NORMAL);
}

void IMode::Transport::Abort()
{
	if (m_state == State::Connecting)
	{
		Send({TYPE_CONNECT_REJECT, m_connection, REASON_FAILED});
		Reset();
		m_callbacks.close();
		return;
	}

	if (m_state != State::Open || m_has_response)
		return;

	m_has_response = true;
	Close(REASON_FAILED);
}

void IMode::Transport::Close(u8 reason)
{
	m_timer = 0;
	m_segment_size = 0;
	m_disconnect_reason = reason;
	m_state = State::Closing;
	SendDisconnect(TYPE_DISCONNECT_REQ);
}

void IMode::Transport::SendSegment()
{
	std::vector<u8> packet = {TYPE_DATA, m_connection, LOGIC_TRANSMIT_SEGMENT | LOGIC_REQUESTED_SEGMENT, m_rx_segment,
		static_cast<u8>(SEGMENT_FLAGS | m_tx_segment), static_cast<u8>(m_segment_size >> 8),
		static_cast<u8>(m_segment_size)};
	const auto data = m_response.begin() + m_response_pos;
	packet.insert(packet.end(), data, data + m_segment_size);
	Send(std::move(packet));
}

void IMode::Transport::SendDisconnect(u8 type)
{
	Send({type, m_connection, m_disconnect_reason, 0});
}

void IMode::Transport::SendSegmentRequest()
{
	Send({TYPE_SEGMENT_REQUEST, m_connection, m_rx_segment});
}

void IMode::Transport::Tick()
{
	const bool waiting = (m_state == State::Closing) || (m_state == State::Open && m_segment_size > 0);
	if (!waiting || ++m_timer < RETRANSMIT_TIMEOUT)
		return;

	m_timer = 0;
	if (m_state == State::Closing)
		SendDisconnect(TYPE_DISCONNECT_REQ);
	else
		SendSegment();
}

void IMode::Transport::Send(std::vector<u8> packet)
{
	packet.insert(packet.begin(), 2, 0);
	const u16 checksum = CalculateChecksum(packet);
	packet[0] = static_cast<u8>(checksum >> 8);
	packet[1] = static_cast<u8>(checksum);
	m_callbacks.send(packet);
}
