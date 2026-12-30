// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Pad/PadIMode.h"

#include "Host.h"

#include "common/Console.h"

#include "IconsFontAwesome.h"

#include <algorithm>

namespace
{
	enum class Command : u8
	{
		QUERY = 0x11,
		SET_PARAMETERS = 0x12, // probably the baud rate and protocol of the phone's port
		WAKE_UP = 0x13,
		EXCHANGE_BLOCK = 0x14,
		EXCHANGE_MESSAGE = 0x15,
		SET_MODE = 0x16, // which one of the two exchange commands is used from now on
		RESET = 0x17,
		EXCHANGE_BYTE = 0x18,
	};
} // namespace

static constexpr u8 ACKNOWLEDGE = 0x5a;

// Flags of the RESET command.
static constexpr u8 RESET_SEND_QUEUE = 0x01;
static constexpr u8 RESET_RECEIVE_QUEUE = 0x02;
static constexpr u8 RESET_SHUT_DOWN = 0x10;

static constexpr size_t STATUS_SIZE = 2;
static constexpr u8 STATUS_AWAKE = 0x01;
// The driver of Shutokou Battle 0 (IMODEMAN 2.01) treats the phone as lost if both bits are clear during a gateway
// connection, newer drivers ignore them. Their exact meaning is not known, needs proper testing.
static constexpr u8 STATUS_CONNECTED = 0x0c;

// Layout of EXCHANGE_BLOCK and EXCHANGE_MESSAGE, both directions use the same one:
// [block] message length, message, XOR checksum, 2 bytes status (response only).
static constexpr size_t DATA_OFFSET = 2;
static constexpr size_t BLOCK_MESSAGE_OFFSET = DATA_OFFSET + IMode::Link::BLOCK_SIZE;
static constexpr size_t BLOCK_MESSAGE_CAPACITY = 2;
static constexpr size_t MESSAGE_CAPACITY = 0x19;

const Pad::ControllerInfo PadIMode::ControllerInfo = {Pad::ControllerType::IMode, "IMode",
	TRANSLATE_NOOP("Pad", "i-mode Adaptor"), ICON_FA_MOBILE_RETRO, {}, {}, Pad::VibrationCapabilities::NoVibration};

// Never pretends to be ejected. That is counted in commands and exists for games which poll their pads all the time, but
// they only talk to the adaptor when they connect. It would seem to be missing for many attempts.
PadIMode::PadIMode(u8 unifiedSlot)
	: PadBase(unifiedSlot, 0)
{
}

PadIMode::~PadIMode() = default;

Pad::ControllerType PadIMode::GetType() const
{
	return Pad::ControllerType::IMode;
}

const Pad::ControllerInfo& PadIMode::GetInfo() const
{
	return ControllerInfo;
}

void PadIMode::Set(u32 index, float value)
{
}

void PadIMode::SetRawAnalogs(const std::tuple<u8, u8> left, const std::tuple<u8, u8> right)
{
}

void PadIMode::SetRawPressureButton(u32 index, const std::tuple<bool, u8> value)
{
}

void PadIMode::SetAxisScale(float deadzone, float scale)
{
}

void PadIMode::SetDiagonalScaleCorrection(bool enabled)
{
}

float PadIMode::GetVibrationScale(u32 motor) const
{
	return 0;
}

void PadIMode::SetVibrationScale(u32 motor, float scale)
{
}

float PadIMode::GetPressureModifier() const
{
	return 0;
}

void PadIMode::SetPressureModifier(float mod)
{
}

void PadIMode::SetButtonDeadzone(float deadzone)
{
}

void PadIMode::SetAnalogInvertL(bool x, bool y)
{
}

void PadIMode::SetAnalogInvertR(bool x, bool y)
{
}

float PadIMode::GetEffectiveInput(u32 index) const
{
	return 0;
}

u8 PadIMode::GetRawInput(u32 index) const
{
	return 0;
}

std::tuple<u8, u8> PadIMode::GetRawLeftAnalog() const
{
	return std::tuple<u8, u8>{Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
}

std::tuple<u8, u8> PadIMode::GetRawRightAnalog() const
{
	return std::tuple<u8, u8>{Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
}

u32 PadIMode::GetButtons() const
{
	return 0;
}

u8 PadIMode::GetPressure(u32 index) const
{
	return 0;
}

bool PadIMode::IsAnalogLightEnabled() const
{
	return false;
}

bool PadIMode::IsAnalogLocked() const
{
	return false;
}

bool PadIMode::Freeze(StateWrapper& sw)
{
	if (!PadBase::Freeze(sw) || !sw.DoMarker("PadIMode"))
		return false;

	// A connection can't be resumed, so loading a state unplugs the phone. The game notices that it is no longer awake
	// and reports a lost connection.
	if (sw.IsReading())
		m_phone.Reset();

	return !sw.HasError();
}

u8 PadIMode::SendCommandByte(u8 commandByte)
{
	return 0xff;
}

static u8 CalculateChecksum(std::span<const u8> data)
{
	u8 checksum = 0;
	for (const u8 value : data)
		checksum ^= value;
	return checksum;
}

void PadIMode::Transact(std::span<const u8> command, std::span<u8> response)
{
	std::fill(response.begin(), response.end(), 0);
	if (command.size() < 5 || response.size() != command.size())
	{
		std::fill(response.begin(), response.end(), 0xff);
		return;
	}

	response[1] = ACKNOWLEDGE;

	switch (static_cast<Command>(command[1]))
	{
		case Command::QUERY:
			response[2] = 0x8e;
			break;

		case Command::SET_PARAMETERS:
			response[2] = 0x6f;
			if (command.size() >= 7)
			{
				response[3] = command[2];
				response[4] = (command[3] > 4) ? 0 : command[3];
			}
			break;

		case Command::WAKE_UP:
			response[2] = 0xc0;
			m_phone.WakeUp();
			break;

		case Command::EXCHANGE_BLOCK:
			ExchangeMessage(command, response, BLOCK_MESSAGE_OFFSET, BLOCK_MESSAGE_CAPACITY, DATA_OFFSET);
			break;

		case Command::EXCHANGE_MESSAGE:
			ExchangeMessage(command, response, DATA_OFFSET, MESSAGE_CAPACITY, DATA_OFFSET);
			break;

		case Command::SET_MODE:
			response[2] = 0x4a;
			break;

		case Command::RESET:
		{
			const u8 flags = command[2];
			response[2] = 0x56;
			if (flags & RESET_SHUT_DOWN)
				m_phone.Reset();
			if (flags & RESET_SEND_QUEUE)
				m_phone.ClearSendQueue();
			if (flags & RESET_RECEIVE_QUEUE)
				m_phone.ClearReceiveQueue();
			break;
		}

		case Command::EXCHANGE_BYTE:
			// Not used by the driver of Check-i-TV, needs proper testing.
			if (command.size() >= 6)
			{
				if (command[2] == 1)
					m_phone.ReceiveMessageBytes(command.subspan(3, 1));
				response[2] = static_cast<u8>(m_phone.ReadMessageBytes(response.subspan(3, 1)));
				m_phone.Tick();
			}
			break;

		default:
			Console.Warning("i-mode: Unknown port command %02X.", command[1]);
			break;
	}

	response[response.size() - STATUS_SIZE] =
		(m_phone.IsAwake() ? STATUS_AWAKE : 0) | (m_phone.IsGatewayConnected() ? STATUS_CONNECTED : 0);
	response[response.size() - STATUS_SIZE + 1] = 0;
}

void PadIMode::ExchangeMessage(std::span<const u8> command, std::span<u8> response, size_t offset, size_t capacity,
	size_t checksum_start)
{
	const size_t checksum_offset = offset + 1 + capacity;
	if (command.size() < checksum_offset + 1 + STATUS_SIZE)
	{
		Console.Warning("i-mode: Port command %02X is too short.", command[1]);
		return;
	}

	const bool has_block = (offset == BLOCK_MESSAGE_OFFSET);
	const std::span<const u8> checked = command.subspan(checksum_start, checksum_offset - checksum_start);
	if (CalculateChecksum(checked) == command[checksum_offset])
	{
		const size_t length = std::min<size_t>(command[offset], capacity);
		m_phone.ReceiveMessageBytes(command.subspan(offset + 1, length));
		if (has_block)
			m_phone.ReceiveBlock(command.subspan<DATA_OFFSET, IMode::Link::BLOCK_SIZE>());
	}
	else
	{
		Console.Warning("i-mode: Port command %02X has a bad checksum, ignoring its data.", command[1]);
	}

	m_phone.Tick();

	if (has_block)
	{
		const IMode::Link::Block block = m_phone.TransmitBlock();
		std::copy(block.begin(), block.end(), response.begin() + DATA_OFFSET);
	}
	response[offset] = static_cast<u8>(m_phone.ReadMessageBytes(response.subspan(offset + 1, capacity)));
	response[checksum_offset] = CalculateChecksum(response.subspan(checksum_start, checksum_offset - checksum_start));
}
