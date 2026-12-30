// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/IMode/IModeLink.h"

#include "common/Console.h"

#include <algorithm>

// LAPB addresses. The DCE sends commands to A and responses with B, the DTE does it the other way round.
static constexpr u8 ADDRESS_A = 0x03;
static constexpr u8 ADDRESS_B = 0x01;

static constexpr u8 POLL_FINAL = 0x10;

static constexpr u8 CONTROL_RR = 0x01;
static constexpr u8 CONTROL_RNR = 0x05;
static constexpr u8 CONTROL_REJ = 0x09;
static constexpr u8 CONTROL_SABM = 0x2f;
static constexpr u8 CONTROL_DISC = 0x43;
static constexpr u8 CONTROL_UA = 0x63;
static constexpr u8 CONTROL_DM = 0x0f;
static constexpr u8 CONTROL_FRMR = 0x87;

// Third byte of every I frame. The driver ignores packets for any other channel.
static constexpr u8 CHANNEL = 0x01;

// The modulo 8 limit is 7, but there is nothing to gain from a full window.
static constexpr size_t WINDOW_SIZE = 4;

// The largest frame the driver can reassemble.
static constexpr size_t MAX_FRAME_SIZE = 0xbc8;

// In blocks, which the driver exchanges once per vblank.
static constexpr u32 ACK_TIMEOUT = 180;

IMode::Link::Link(PacketCallback on_packet, DownCallback on_down)
	: m_on_packet(std::move(on_packet))
	, m_on_down(std::move(on_down))
{
}

void IMode::Link::Reset()
{
	m_up = false;
	m_peer_busy = false;
	m_adaptor_hold = false;
	m_reject_sent = false;
	m_vs = 0;
	m_va = 0;
	m_vr = 0;
	m_ack_timer = 0;
	m_packets.clear();
	m_unacked.clear();
	m_frames.clear();
	m_frame_pos = 0;
	m_rx_frame.clear();
}

u16 IMode::Link::CalculateFCS(std::span<const u8> data)
{
	u16 crc = 0xffff;
	for (const u8 value : data)
	{
		crc ^= value;
		for (int i = 0; i < 8; i++)
			crc = (crc & 1) ? ((crc >> 1) ^ 0x8408) : (crc >> 1);
	}
	return static_cast<u16>(~crc);
}

void IMode::Link::ReceiveBlock(std::span<const u8, BLOCK_SIZE> block)
{
	// The last byte holds flags, the rest is a list of fragments: a length byte (bit7: last fragment of the frame)
	// followed by the data. A length of zero ends the list.
	const size_t end = BLOCK_SIZE - 1;
	m_adaptor_hold = (block[end] & 1) != 0;

	size_t pos = 0;
	while (pos < end)
	{
		const u8 header = block[pos++];
		const size_t length = header & 0x7f;
		if (length == 0)
			break;
		if (pos + length > end)
		{
			Console.Warning("i-mode: Fragment exceeds the block, dropping the frame.");
			m_rx_frame.clear();
			break;
		}

		m_rx_frame.insert(m_rx_frame.end(), block.begin() + pos, block.begin() + pos + length);
		pos += length;

		if (header & 0x80)
		{
			const std::vector<u8> frame(std::move(m_rx_frame));
			m_rx_frame.clear();
			HandleFrame(frame);
		}
		else if (m_rx_frame.size() > MAX_FRAME_SIZE)
		{
			Console.Warning("i-mode: Frame is too long, dropping it.");
			m_rx_frame.clear();
		}
	}
}

IMode::Link::Block IMode::Link::TransmitBlock()
{
	if (!m_unacked.empty() && ++m_ack_timer >= ACK_TIMEOUT)
	{
		DevCon.WriteLn("i-mode: No acknowledgement, sending %zu frame(s) again.", m_unacked.size());
		Retransmit();
	}

	PumpPackets();

	Block block = {};
	if (m_frames.empty() || m_adaptor_hold)
		return block;

	const std::vector<u8>& frame = m_frames.front();
	const size_t length = std::min(frame.size() - m_frame_pos, MAX_FRAGMENT_SIZE);
	const bool last = (m_frame_pos + length) == frame.size();
	block[0] = static_cast<u8>(length) | (last ? 0x80 : 0);
	std::copy_n(frame.begin() + m_frame_pos, length, block.begin() + 1);
	if (last)
	{
		m_frames.pop_front();
		m_frame_pos = 0;
	}
	else
	{
		m_frame_pos += length;
	}
	return block;
}

void IMode::Link::SendPacket(std::span<const u8> packet)
{
	if (m_up)
		m_packets.emplace_back(packet.begin(), packet.end());
}

void IMode::Link::HandleFrame(std::span<const u8> frame)
{
	if (frame.size() < 4)
		return;

	const std::span<const u8> content = frame.first(frame.size() - 2);
	const u16 fcs = static_cast<u16>(frame[frame.size() - 2] | (frame[frame.size() - 1] << 8));
	if (CalculateFCS(content) != fcs)
	{
		Console.Warning("i-mode: Dropping a frame with a bad FCS.");
		return;
	}

	const u8 address = content[0];
	const u8 control = content[1];
	const u8 poll = control & POLL_FINAL;

	if ((control & 1) == 0)
	{
		HandleInformation(content);
		return;
	}

	if ((control & 2) == 0)
	{
		if (!m_up)
		{
			SendControl(ADDRESS_B, CONTROL_DM | poll);
			return;
		}

		const u8 type = control & 0x0f;
		Acknowledge(control >> 5);
		m_peer_busy = (type == CONTROL_RNR);
		if (type == CONTROL_REJ)
			Retransmit();

		// An F bit without a preceding P bit is a protocol error for the driver, so only answer real polls.
		if (address == ADDRESS_B && poll)
			SendControl(ADDRESS_B, CONTROL_RR | POLL_FINAL | (m_vr << 5));
		return;
	}

	switch (control & ~POLL_FINAL)
	{
		case CONTROL_SABM:
			if (m_up)
				Disconnect();
			Reset();
			m_up = true;
			SendControl(ADDRESS_B, CONTROL_UA | poll);
			DevCon.WriteLn("i-mode: Link is up.");
			break;

		case CONTROL_DISC:
		{
			const bool was_up = m_up;
			Disconnect();
			SendControl(ADDRESS_B, (was_up ? CONTROL_UA : CONTROL_DM) | poll);
			break;
		}

		case CONTROL_DM:
		case CONTROL_FRMR:
			Disconnect();
			break;

		case CONTROL_UA:
			break;

		default:
			Console.Warning("i-mode: Unknown link control byte %02X.", control);
			break;
	}
}

void IMode::Link::HandleInformation(std::span<const u8> frame)
{
	const u8 control = frame[1];
	const u8 poll = control & POLL_FINAL;
	if (!m_up)
	{
		SendControl(ADDRESS_B, CONTROL_DM | poll);
		return;
	}

	Acknowledge(control >> 5);

	const u8 ns = (control >> 1) & 7;
	if (ns != m_vr)
	{
		// Only one REJ per gap. Polls still need an answer.
		if (!m_reject_sent || poll)
			SendControl(ADDRESS_B, (m_reject_sent ? CONTROL_RR : CONTROL_REJ) | poll | (m_vr << 5));
		m_reject_sent = true;
		return;
	}

	m_reject_sent = false;
	m_vr = (m_vr + 1) & 7;
	SendControl(ADDRESS_B, CONTROL_RR | poll | (m_vr << 5));

	if (frame.size() > 3 && frame[2] == CHANNEL)
		m_on_packet(frame.subspan(3));
}

void IMode::Link::Acknowledge(u8 nr)
{
	const size_t count = (nr - m_va) & 7;
	if (count == 0)
		return;
	if (count > m_unacked.size())
	{
		Console.Warning("i-mode: Ignoring an acknowledgement for unsent frames (nr=%u va=%u vs=%u).", nr, m_va, m_vs);
		return;
	}

	m_unacked.erase(m_unacked.begin(), m_unacked.begin() + count);
	m_va = nr;
	m_ack_timer = 0;
}

void IMode::Link::Disconnect()
{
	if (!m_up)
		return;

	DevCon.WriteLn("i-mode: Link is down.");
	Reset();
	m_on_down();
}

void IMode::Link::SendControl(u8 address, u8 control)
{
	SendFrame({address, control});
}

void IMode::Link::SendFrame(std::vector<u8> frame)
{
	const u16 fcs = CalculateFCS(frame);
	frame.push_back(static_cast<u8>(fcs));
	frame.push_back(static_cast<u8>(fcs >> 8));
	m_frames.push_back(std::move(frame));
}

void IMode::Link::PumpPackets()
{
	while (m_up && !m_peer_busy && !m_packets.empty() && m_unacked.size() < WINDOW_SIZE)
	{
		const std::vector<u8> packet(std::move(m_packets.front()));
		m_packets.pop_front();

		std::vector<u8> frame = {ADDRESS_A, static_cast<u8>((m_vr << 5) | (m_vs << 1)), CHANNEL};
		frame.insert(frame.end(), packet.begin(), packet.end());
		if (m_unacked.empty())
			m_ack_timer = 0;
		m_unacked.push_back(packet);
		m_vs = (m_vs + 1) & 7;
		SendFrame(std::move(frame));
	}
}

void IMode::Link::Retransmit()
{
	// Go back N: put everything that is not acknowledged in front of the queue and count from V(A) again.
	m_packets.insert(m_packets.begin(), m_unacked.begin(), m_unacked.end());
	m_unacked.clear();
	m_vs = m_va;
	m_ack_timer = 0;
}
