// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Pad/PadTrain.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Sio.h"
#include "SIO/Sio0.h"

#include "Common.h"
#include "Host.h"
#include "Input/InputManager.h"

#include "common/SettingsInterface.h"

#include "IconsFontAwesome.h"
#include "IconsPromptFont.h"

#include <cmath>

static const InputBindingInfo s_bindings[] = {
	// clang-format off
	{"Power", TRANSLATE_NOOP("Pad", "Power"), ICON_PF_LEFT_ANALOG_DOWN, InputBindingInfo::Type::HalfAxis, PadTrain::Inputs::PAD_POWER, GenericInputBinding::LeftStickDown},
	{"Brake", TRANSLATE_NOOP("Pad", "Brake"), ICON_PF_LEFT_ANALOG_UP, InputBindingInfo::Type::HalfAxis, PadTrain::Inputs::PAD_BRAKE, GenericInputBinding::LeftStickUp},
	{"PowerUp", TRANSLATE_NOOP("Pad", "Power Up"), nullptr, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_POWER_UP, GenericInputBinding::R1},
	{"PowerDown", TRANSLATE_NOOP("Pad", "Power Down"), nullptr, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_POWER_DOWN, GenericInputBinding::L1},
	{"BrakeUp", TRANSLATE_NOOP("Pad", "Brake Up"), nullptr, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_BRAKE_UP, GenericInputBinding::R2},
	{"BrakeDown", TRANSLATE_NOOP("Pad", "Brake Down"), nullptr, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_BRAKE_DOWN, GenericInputBinding::L2},
	{"A", TRANSLATE_NOOP("Pad", "A Button"), ICON_PF_BUTTON_A, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_A, GenericInputBinding::Square},
	{"B", TRANSLATE_NOOP("Pad", "B Button"), ICON_PF_BUTTON_B, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_B, GenericInputBinding::Cross},
	{"C", TRANSLATE_NOOP("Pad", "C Button"), ICON_PF_BUTTON_C, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_C, GenericInputBinding::Circle},
	{"Select", TRANSLATE_NOOP("Pad", "Select"), ICON_PF_SELECT_SHARE, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_SELECT, GenericInputBinding::Select},
	{"Start", TRANSLATE_NOOP("Pad", "Start"), ICON_PF_START, InputBindingInfo::Type::Button, PadTrain::Inputs::PAD_START, GenericInputBinding::Start},
	// clang-format on
};

static const SettingInfo s_settings[] = {
	{SettingInfo::Type::Boolean, "OneHandle", TRANSLATE_NOOP("Pad", "One Handle"),
		TRANSLATE_NOOP("Pad", "Emulates the controller with a single handle for power and brake. Power Up and Power Down move it all the way from the emergency brake to full power."),
		"false"},
};

const Pad::ControllerInfo PadTrain::ControllerInfo = {Pad::ControllerType::Train, "Train",
	TRANSLATE_NOOP("Pad", "Densha de GO! Controller"), ICON_FA_TRAIN, s_bindings, s_settings,
	Pad::VibrationCapabilities::NoVibration};

/// The buttons of a digital controller, 0 is pressed.
union TrainPadButtons
{
	struct
	{
		u16 select : 1;
		u16 : 2; // L3 and R3
		u16 start : 1;
		u16 up : 1; // up and down are always pressed, the games recognize the controller by that
		u16 power3 : 1; // right
		u16 down : 1;
		u16 power2 : 1; // left
		u16 brake2 : 1; // L2
		u16 brake4 : 1; // R2
		u16 brake1 : 1; // L1
		u16 brake3 : 1; // R1
		u16 power1 : 1; // triangle
		u16 c : 1; // circle
		u16 b : 1; // cross
		u16 a : 1; // square
	};
	u16 bits;
};
static_assert(sizeof(TrainPadButtons) == 2);

PadTrain::PadTrain(u8 unifiedSlot, size_t ejectTicks)
	: PadBase(unifiedSlot, ejectTicks)
{
	currentMode = Pad::Mode::DIGITAL;
}

PadTrain::~PadTrain() = default;

Pad::ControllerType PadTrain::GetType() const
{
	return Pad::ControllerType::Train;
}

const Pad::ControllerInfo& PadTrain::GetInfo() const
{
	return ControllerInfo;
}

u8 PadTrain::AxisToNotch(float value, u8 old_notch, u8 notches)
{
	const float position = std::clamp(value, 0.0f, 1.0f) * static_cast<float>(notches);
	if (std::abs(position - static_cast<float>(old_notch)) < 0.6f)
		return old_notch;

	return static_cast<u8>(std::lround(position));
}

void PadTrain::MoveAxis(Inputs input)
{
	const bool is_power = (input == PAD_POWER);
	u8& axis = is_power ? m_power_axis : m_brake_axis;
	const u8 notch = AxisToNotch(rawInputs[input] / 255.0f, axis, is_power ? POWER_NOTCHES : BRAKE_NOTCHES);
	if (notch == axis)
		return;

	axis = notch;
	(is_power ? m_power : m_brake) = notch;
	if (m_one_handle && notch != 0)
		(is_power ? m_brake : m_power) = 0;
}

void PadTrain::PressButton(Inputs input)
{
	// The single handle goes from the emergency brake over the brake notches to the neutral position and then to full power.
	switch (input)
	{
		case PAD_POWER_UP:
			if (m_one_handle && m_brake > 0)
				m_brake--;
			else if (m_power < POWER_NOTCHES)
				m_power++;
			break;
		case PAD_POWER_DOWN:
			if (m_power > 0)
				m_power--;
			else if (m_one_handle && m_brake < BRAKE_NOTCHES)
				m_brake++;
			break;
		case PAD_BRAKE_UP:
			if (m_one_handle && m_power > 0)
				m_power--;
			else if (m_brake < BRAKE_NOTCHES)
				m_brake++;
			break;
		case PAD_BRAKE_DOWN:
			if (m_brake > 0)
				m_brake--;
			break;
		default:
			break;
	}
}

void PadTrain::Set(u32 index, float value)
{
	if (index >= LENGTH)
		return;

	const Inputs input = static_cast<Inputs>(index);
	const bool was_pressed = IsPressed(input);
	rawInputs[index] = static_cast<u8>(std::clamp(value * 255.0f, 0.0f, 255.0f));
	if (input == PAD_POWER || input == PAD_BRAKE)
		MoveAxis(input);
	else if (!was_pressed && IsPressed(input))
		PressButton(input);
}

void PadTrain::SetRawAnalogs(const std::tuple<u8, u8> left, const std::tuple<u8, u8> right)
{
}

void PadTrain::SetRawPressureButton(u32 index, const std::tuple<bool, u8> value)
{
	Set(index, std::get<1>(value) / 255.0f);
}

void PadTrain::SetAxisScale(float deadzone, float scale)
{
}

void PadTrain::SetDiagonalScaleCorrection(bool enabled)
{
}

float PadTrain::GetVibrationScale(u32 motor) const
{
	return 0.0f;
}

void PadTrain::SetVibrationScale(u32 motor, float scale)
{
}

float PadTrain::GetPressureModifier() const
{
	return 0.0f;
}

void PadTrain::SetPressureModifier(float mod)
{
}

void PadTrain::SetButtonDeadzone(float deadzone)
{
}

void PadTrain::SetAnalogInvertL(bool x, bool y)
{
}

void PadTrain::SetAnalogInvertR(bool x, bool y)
{
}

float PadTrain::GetEffectiveInput(u32 index) const
{
	return GetRawInput(index) / 255.0f;
}

u8 PadTrain::GetRawInput(u32 index) const
{
	return (index < LENGTH) ? rawInputs[index] : 0;
}

std::tuple<u8, u8> PadTrain::GetRawLeftAnalog() const
{
	return {Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
}

std::tuple<u8, u8> PadTrain::GetRawRightAnalog() const
{
	return {Pad::ANALOG_NEUTRAL_POSITION, Pad::ANALOG_NEUTRAL_POSITION};
}

u8 PadTrain::GetPressure(u32 index) const
{
	return 0;
}

bool PadTrain::IsAnalogLightEnabled() const
{
	return false;
}

bool PadTrain::IsAnalogLocked() const
{
	return false;
}

u32 PadTrain::GetButtons() const
{
	// Which bits are pressed at each notch, the first signal is the lowest bit.
	static constexpr u8 power_signals[POWER_NOTCHES + 1] = {0b110, 0b101, 0b100, 0b011, 0b010, 0b001};
	// Released, B1 to B8 and emergency. There are five more positions without a click between the last two, which aren't emulated.
	static constexpr u8 brake_signals[BRAKE_NOTCHES + 1] = {
		0b1110, 0b1101, 0b1100, 0b1011, 0b1010, 0b1001, 0b1000, 0b0111, 0b0110, 0b0000};

	const u8 power = power_signals[m_power];
	const u8 brake = brake_signals[m_brake];

	TrainPadButtons buttons = {.bits = 0xffff};
	buttons.up = 0;
	buttons.down = 0;
	buttons.power1 = !(power & 1);
	buttons.power2 = !(power & 2);
	buttons.power3 = !(power & 4);
	buttons.brake1 = !(brake & 1);
	buttons.brake2 = !(brake & 2);
	buttons.brake3 = !(brake & 4);
	buttons.brake4 = !(brake & 8);
	buttons.a = !IsPressed(PAD_A);
	buttons.b = !IsPressed(PAD_B);
	buttons.c = !IsPressed(PAD_C);
	buttons.select = !IsPressed(PAD_SELECT);
	buttons.start = !IsPressed(PAD_START);
	return buttons.bits;
}

void PadTrain::LoadSettings(const SettingsInterface& si, const char* section)
{
	m_one_handle = si.GetBoolValue(section, "OneHandle", false);
	if (m_one_handle && m_brake > 0)
		m_power = 0;
}

bool PadTrain::Freeze(StateWrapper& sw)
{
	if (!PadBase::Freeze(sw) || !sw.DoMarker("PadTrain"))
		return false;

	sw.Do(&m_power);
	sw.Do(&m_brake);
	m_power = std::min(m_power, POWER_NOTCHES);
	m_brake = std::min(m_brake, BRAKE_NOTCHES);
	return !sw.HasError();
}

u8 PadTrain::SendCommandByte(u8 commandByte)
{
	const u32 position = static_cast<u32>(commandBytesReceived++);
	if (position == 0)
		return 0x00;

	if (position == 1)
	{
		// Only the poll command is known, there is no configuration mode.
		currentCommand = static_cast<Pad::Command>(commandByte);
		if (currentCommand != Pad::Command::POLL)
			g_Sio0.SetAcknowledge(false);
		return static_cast<u8>(currentMode);
	}

	if (currentCommand != Pad::Command::POLL)
		return 0xff;

	switch (position)
	{
		case 2:
			return 0x5a;
		case 3:
			return static_cast<u8>(GetButtons());
		case 4:
			g_Sio0.SetAcknowledge(false);
			return static_cast<u8>(GetButtons() >> 8);
		default:
			return 0xff;
	}
}

bool PadTrain::IsCommandRejected() const
{
	return (currentCommand != Pad::Command::POLL);
}
