// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/Pad/PadDVDRemoteControl.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Sio0.h"

#include "Common.h"
#include "Counters.h"
#include "Host.h"
#include "Input/InputManager.h"

#include "IconsPromptFont.h"

static const InputBindingInfo s_bindings[] = {
	// clang-format off
	{"Open_Close", TRANSLATE_NOOP("Pad", "Open/Close"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_OPENCLOSE, GenericInputBinding::Unknown},
	{"Reset", TRANSLATE_NOOP("Pad", "Reset"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_RESET, GenericInputBinding::Unknown},
	{"Audio", TRANSLATE_NOOP("Pad", "Audio"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_AUDIO, GenericInputBinding::Unknown},
	{"Shuffle", TRANSLATE_NOOP("Pad", "Shuffle"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SHUFFLE, GenericInputBinding::Unknown},
	{"Button_1", TRANSLATE_NOOP("Pad", "1"), ICON_PF_1, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_1, GenericInputBinding::Unknown},
	{"Button_2", TRANSLATE_NOOP("Pad", "2"), ICON_PF_2, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_2, GenericInputBinding::Unknown},
	{"Button_3", TRANSLATE_NOOP("Pad", "3"), ICON_PF_3, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_3, GenericInputBinding::Unknown},
	{"Angle", TRANSLATE_NOOP("Pad", "Angle"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_ANGLE, GenericInputBinding::Unknown},
	{"Program", TRANSLATE_NOOP("Pad", "Program"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_PROGRAM, GenericInputBinding::Unknown},
	{"Button_4", TRANSLATE_NOOP("Pad", "4"), ICON_PF_4, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_4, GenericInputBinding::Unknown},
	{"Button_5", TRANSLATE_NOOP("Pad", "5"), ICON_PF_5, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_5, GenericInputBinding::Unknown},
	{"Button_6", TRANSLATE_NOOP("Pad", "6"), ICON_PF_6, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_6, GenericInputBinding::Unknown},
	{"Subtitle", TRANSLATE_NOOP("Pad", "Subtitle"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SUBTITLE, GenericInputBinding::Unknown},
	{"Repeat", TRANSLATE_NOOP("Pad", "Repeat"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_REPEAT, GenericInputBinding::Unknown},
	{"Button_7", TRANSLATE_NOOP("Pad", "7"), ICON_PF_7, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_7, GenericInputBinding::Unknown},
	{"Button_8", TRANSLATE_NOOP("Pad", "8"), ICON_PF_8, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_8, GenericInputBinding::Unknown},
	{"Button_9", TRANSLATE_NOOP("Pad", "9"), ICON_PF_9, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_9, GenericInputBinding::Unknown},
	{"SlowDown", TRANSLATE_NOOP("Pad", "Slow -"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SLOW_DOWN, GenericInputBinding::Unknown},
	{"SlowUp", TRANSLATE_NOOP("Pad", "Slow +"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SLOW_UP, GenericInputBinding::Unknown},
	{"Clear", TRANSLATE_NOOP("Pad", "Clear"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_CLEAR, GenericInputBinding::Unknown},
	{"Button_0", TRANSLATE_NOOP("Pad", "0"), ICON_PF_0, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_BTN_0, GenericInputBinding::Unknown},
	{"Time", TRANSLATE_NOOP("Pad", "Time"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_TIME, GenericInputBinding::Unknown},
	{"ScanDown", TRANSLATE_NOOP("Pad", "Scan -"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SCAN_DOWN, GenericInputBinding::Unknown},
	{"ScanUp", TRANSLATE_NOOP("Pad", "Scan +"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SCAN_UP, GenericInputBinding::Unknown},
	{"Prev", TRANSLATE_NOOP("Pad", "Prev"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_PREV, GenericInputBinding::Unknown},
	{"Next", TRANSLATE_NOOP("Pad", "Next"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_NEXT, GenericInputBinding::Unknown},
	{"A_B", TRANSLATE_NOOP("Pad", "A-B"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_A_B, GenericInputBinding::Unknown},
	{"Play", TRANSLATE_NOOP("Pad", "Play"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_PLAY, GenericInputBinding::Unknown},
	{"Pause", TRANSLATE_NOOP("Pad", "Pause"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_PAUSE, GenericInputBinding::Unknown},
	{"Stop", TRANSLATE_NOOP("Pad", "Stop"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_STOP, GenericInputBinding::Unknown},
	{"Display", TRANSLATE_NOOP("Pad", "Display"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_DISPLAY, GenericInputBinding::Unknown},
	{"Top_Menu", TRANSLATE_NOOP("Pad", "Top Menu"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_TOP_MENU, GenericInputBinding::Unknown},
	{"Menu", TRANSLATE_NOOP("Pad", "Menu"), nullptr, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_MENU, GenericInputBinding::Unknown},
	{"Return", TRANSLATE_NOOP("Pad", "Return"), ICON_PF_BACKSPACE, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_RETURN, GenericInputBinding::Unknown},
	{"Triangle", TRANSLATE_NOOP("Pad", "Triangle"), ICON_PF_BUTTON_TRIANGLE, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_TRIANGLE, GenericInputBinding::Triangle},
	{"Up", TRANSLATE_NOOP("Pad", "D-Pad Up"), ICON_PF_DPAD_UP, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_UP, GenericInputBinding::DPadUp},
	{"Circle", TRANSLATE_NOOP("Pad", "Circle"), ICON_PF_BUTTON_CIRCLE, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_CIRCLE, GenericInputBinding::Circle},
	{"Left", TRANSLATE_NOOP("Pad", "D-Pad Left"), ICON_PF_DPAD_LEFT, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_LEFT, GenericInputBinding::DPadLeft},
	{"Enter", TRANSLATE_NOOP("Pad", "Enter"), ICON_PF_ENTER, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_ENTER, GenericInputBinding::Unknown},
	{"Right", TRANSLATE_NOOP("Pad", "D-Pad Right"), ICON_PF_DPAD_RIGHT, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_RIGHT, GenericInputBinding::DPadRight},
	{"Square", TRANSLATE_NOOP("Pad", "Square"), ICON_PF_BUTTON_SQUARE, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SQUARE, GenericInputBinding::Square},
	{"Down", TRANSLATE_NOOP("Pad", "D-Pad Down"), ICON_PF_DPAD_DOWN, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_DOWN, GenericInputBinding::DPadDown},
	{"Cross", TRANSLATE_NOOP("Pad", "Cross"), ICON_PF_BUTTON_CROSS, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_CROSS, GenericInputBinding::Cross},
	{"L1", TRANSLATE_NOOP("Pad", "L1 (Left Bumper)"), ICON_PF_LEFT_SHOULDER_L1, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_L1, GenericInputBinding::L1},
	{"L3", TRANSLATE_NOOP("Pad", "L3 (Left Stick Button)"), ICON_PF_LEFT_ANALOG_CLICK, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_L3, GenericInputBinding::L3},
	{"R3", TRANSLATE_NOOP("Pad", "R3 (Right Stick Button)"), ICON_PF_RIGHT_ANALOG_CLICK, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_R3, GenericInputBinding::R3},
	{"R1", TRANSLATE_NOOP("Pad", "R1 (Right Bumper)"), ICON_PF_RIGHT_SHOULDER_R1, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_R1, GenericInputBinding::R1},
	{"L2", TRANSLATE_NOOP("Pad", "L2 (Left Trigger)"), ICON_PF_LEFT_TRIGGER_L2, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_L2, GenericInputBinding::L2},
	{"Select", TRANSLATE_NOOP("Pad", "Select"), ICON_PF_SELECT_SHARE, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_SELECT, GenericInputBinding::Select},
	{"Start", TRANSLATE_NOOP("Pad", "Start"), ICON_PF_START, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_START, GenericInputBinding::Start},
	{"R2", TRANSLATE_NOOP("Pad", "R2 (Right Trigger)"), ICON_PF_RIGHT_TRIGGER_R2, InputBindingInfo::Type::Button, PadDVDRemoteControl::Inputs::PAD_R2, GenericInputBinding::R2},
	// clang-format on
};

namespace
{
	enum InfraredCommand : u8
	{
		IR_POLL = 0x04,
		IR_SET_MODE = 0x06,
		IR_FIND = 0x0f,
	};

	// Parameter of IR_SET_MODE, used at boot and when the driver is closed.
	constexpr u8 IR_MODE_DIGITAL_PAD = 0x03;

	constexpr u8 INFRARED_RECEIVER_ID = 0x12;
	constexpr u8 INFRARED_CODE_BITS = 20;

	// The remote control has the buttons of two devices.
	constexpr u32 DEVICE_DVD = 0x49d;
	constexpr u32 DEVICE_PS2 = 0xdad;
	constexpr u16 NO_COMMAND = 0xffff;

	struct ButtonInfo
	{
		u16 dvd_command;
		u16 ps2_command;
		u16 pad_button;
	};
} // namespace

// In the order of PadDVDRemoteControl::Inputs.
static constexpr ButtonInfo s_buttons[] = {
	{NO_COMMAND, 0x16, 0}, // PAD_OPENCLOSE
	{NO_COMMAND, 0x15, 0}, // PAD_RESET
	{0x64, NO_COMMAND, 0}, // PAD_AUDIO
	{0x35, NO_COMMAND, 0}, // PAD_SHUFFLE
	{0x00, NO_COMMAND, 0}, // PAD_BTN_1
	{0x01, NO_COMMAND, 0}, // PAD_BTN_2
	{0x02, NO_COMMAND, 0}, // PAD_BTN_3
	{0x65, NO_COMMAND, 0}, // PAD_ANGLE
	{0x1f, NO_COMMAND, 0}, // PAD_PROGRAM
	{0x03, NO_COMMAND, 0}, // PAD_BTN_4
	{0x04, NO_COMMAND, 0}, // PAD_BTN_5
	{0x05, NO_COMMAND, 0}, // PAD_BTN_6
	{0x63, NO_COMMAND, 0}, // PAD_SUBTITLE
	{0x2c, NO_COMMAND, 0}, // PAD_REPEAT
	{0x06, NO_COMMAND, 0}, // PAD_BTN_7
	{0x07, NO_COMMAND, 0}, // PAD_BTN_8
	{0x08, NO_COMMAND, 0}, // PAD_BTN_9
	{0x60, NO_COMMAND, 0}, // PAD_SLOW_DOWN
	{0x61, NO_COMMAND, 0}, // PAD_SLOW_UP
	{0x0f, NO_COMMAND, 0}, // PAD_CLEAR
	{0x09, NO_COMMAND, 0}, // PAD_BTN_0
	{0x28, NO_COMMAND, 0}, // PAD_TIME
	{0x33, NO_COMMAND, 0}, // PAD_SCAN_DOWN
	{0x34, NO_COMMAND, 0}, // PAD_SCAN_UP
	{0x30, NO_COMMAND, 0}, // PAD_PREV
	{0x31, NO_COMMAND, 0}, // PAD_NEXT
	{0x2a, NO_COMMAND, 0}, // PAD_A_B
	{0x32, NO_COMMAND, 0}, // PAD_PLAY
	{0x39, NO_COMMAND, 0}, // PAD_PAUSE
	{0x38, NO_COMMAND, 0}, // PAD_STOP
	{0x54, NO_COMMAND, 0}, // PAD_DISPLAY
	{0x1a, NO_COMMAND, 0}, // PAD_TOP_MENU
	{0x1b, NO_COMMAND, 0}, // PAD_MENU
	{0x0e, NO_COMMAND, 0}, // PAD_RETURN
	{NO_COMMAND, 0x5c, 1 << 12}, // PAD_TRIANGLE
	{0x79, 0x54, 1 << 4}, // PAD_UP
	{NO_COMMAND, 0x5d, 1 << 13}, // PAD_CIRCLE
	{0x7b, 0x57, 1 << 7}, // PAD_LEFT
	{0x0b, NO_COMMAND, 0}, // PAD_ENTER
	{0x7c, 0x55, 1 << 5}, // PAD_RIGHT
	{NO_COMMAND, 0x5f, 1 << 15}, // PAD_SQUARE
	{0x7a, 0x56, 1 << 6}, // PAD_DOWN
	{NO_COMMAND, 0x5e, 1 << 14}, // PAD_CROSS
	{NO_COMMAND, 0x5a, 1 << 10}, // PAD_L1
	{NO_COMMAND, 0x51, 1 << 1}, // PAD_L3
	{NO_COMMAND, 0x52, 1 << 2}, // PAD_R3
	{NO_COMMAND, 0x5b, 1 << 11}, // PAD_R1
	{NO_COMMAND, 0x58, 1 << 8}, // PAD_L2
	{NO_COMMAND, 0x50, 1 << 0}, // PAD_SELECT
	{NO_COMMAND, 0x53, 1 << 3}, // PAD_START
	{NO_COMMAND, 0x59, 1 << 9}, // PAD_R2
};
static_assert(std::size(s_buttons) == PadDVDRemoteControl::LENGTH);

const Pad::ControllerInfo PadDVDRemoteControl::ControllerInfo = {Pad::ControllerType::DVDRemoteControl, "DVDRemoteControl",
	TRANSLATE_NOOP("Pad", "DVD Remote Control"), ICON_PF_GAMEPAD_ALT, s_bindings, {}, Pad::VibrationCapabilities::NoVibration};

PadDVDRemoteControl::PadDVDRemoteControl(u8 unifiedSlot, size_t ejectTicks)
	: PadBase(unifiedSlot, ejectTicks)
{
	currentMode = Pad::Mode::DIGITAL;
}

PadDVDRemoteControl::~PadDVDRemoteControl() = default;

PadDVDRemoteControl* PadDVDRemoteControl::Find()
{
	for (u32 i = 0; i < Pad::NUM_CONTROLLER_PORTS; i++)
	{
		PadBase* const pad = Pad::GetPad(i);
		if (pad && pad->GetType() == Pad::ControllerType::DVDRemoteControl)
			return static_cast<PadDVDRemoteControl*>(pad);
	}
	return nullptr;
}

void PadDVDRemoteControl::Set(u32 index, float value)
{
	if (index >= LENGTH)
		return;

	if (value < 0.5f)
	{
		if (m_button == index)
			m_button = NO_BUTTON;
	}
	else if (m_button != index)
	{
		m_button = index;
		m_button_frame = g_FrameCount;
	}
}

Pad::ControllerType PadDVDRemoteControl::GetType() const
{
	return Pad::ControllerType::DVDRemoteControl;
}

const Pad::ControllerInfo& PadDVDRemoteControl::GetInfo() const
{
	return ControllerInfo;
}

void PadDVDRemoteControl::SetRawAnalogs(const std::tuple<u8, u8> left, const std::tuple<u8, u8> right)
{
}

void PadDVDRemoteControl::SetRawPressureButton(u32 index, const std::tuple<bool, u8> value)
{
}

void PadDVDRemoteControl::SetAxisScale(float deadzone, float scale)
{
}

void PadDVDRemoteControl::SetDiagonalScaleCorrection(bool enabled)
{
}

float PadDVDRemoteControl::GetVibrationScale(u32 motor) const
{
	return 0;
}

void PadDVDRemoteControl::SetVibrationScale(u32 motor, float scale)
{
}

float PadDVDRemoteControl::GetPressureModifier() const
{
	return 0;
}

void PadDVDRemoteControl::SetPressureModifier(float mod)
{
}

void PadDVDRemoteControl::SetButtonDeadzone(float deadzone)
{
}

void PadDVDRemoteControl::SetAnalogInvertL(bool x, bool y)
{
}

void PadDVDRemoteControl::SetAnalogInvertR(bool x, bool y)
{
}

float PadDVDRemoteControl::GetEffectiveInput(u32 index) const
{
	return (index == m_button) ? 1.0f : 0.0f;
}

u8 PadDVDRemoteControl::GetRawInput(u32 index) const
{
	return (index == m_button) ? 255 : 0;
}

std::tuple<u8, u8> PadDVDRemoteControl::GetRawLeftAnalog() const
{
	return std::tuple<u8, u8>{0, 0};
}

std::tuple<u8, u8> PadDVDRemoteControl::GetRawRightAnalog() const
{
	return std::tuple<u8, u8>{0, 0};
}

u32 PadDVDRemoteControl::GetButtons() const
{
	return 0;
}

u8 PadDVDRemoteControl::GetPressure(u32 index) const
{
	return 0;
}

bool PadDVDRemoteControl::IsAnalogLightEnabled() const
{
	return false;
}

bool PadDVDRemoteControl::IsAnalogLocked() const
{
	return false;
}

bool PadDVDRemoteControl::Freeze(StateWrapper& sw)
{
	if (!PadBase::Freeze(sw) || !sw.DoMarker("PadDVDRemoteControl"))
		return false;

	sw.Do(&m_digital_pad_enabled);
	return !sw.HasError();
}

PadDVDRemoteControl::InfraredData PadDVDRemoteControl::GetInfraredData() const
{
	if (m_button == NO_BUTTON)
		return {};

	// The direction buttons send the codes of both devices in turn.
	const ButtonInfo& button = s_buttons[m_button];
	const bool ps2 = (button.dvd_command == NO_COMMAND) ||
					 (button.ps2_command != NO_COMMAND && ((g_FrameCount - m_button_frame) & 1) != 0);
	const u32 code = ((ps2 ? DEVICE_PS2 : DEVICE_DVD) << 12) | ((ps2 ? button.ps2_command : button.dvd_command) << 4);
	return {INFRARED_CODE_BITS, {static_cast<u8>(code >> 16), static_cast<u8>(code >> 8), static_cast<u8>(code)}};
}

u8 PadDVDRemoteControl::SendInfraredCommandByte(u8 commandByte)
{
	const size_t position = commandBytesReceived++;
	switch (position)
	{
		case 1:
			m_infrared_command = commandByte;
			m_infrared_data = GetInfraredData();
			// The receiver stops being a controller while a driver for the remote control uses it.
			if (commandByte == IR_POLL || commandByte == IR_FIND)
				m_digital_pad_enabled = false;
			return INFRARED_RECEIVER_ID;
		case 2:
			if (m_infrared_command == IR_SET_MODE && commandByte == IR_MODE_DIGITAL_PAD)
				m_digital_pad_enabled = true;
			return 0x5a;
		case 3:
			return m_infrared_data.bits;
		case 4:
		case 5:
		case 6:
			return m_infrared_data.code[position - 4];
		default:
			return 0x00;
	}
}

u8 PadDVDRemoteControl::SendCommandByte(u8 commandByte)
{
	const size_t position = commandBytesReceived++;
	if (position == 0)
		return 0x00;

	if (position == 1)
		currentCommand = static_cast<Pad::Command>(commandByte);

	// Like other digital controllers it only knows the poll command.
	if (IsCommandRejected())
	{
		g_Sio0.SetAcknowledge(false);
		return 0xff;
	}

	switch (position)
	{
		case 1:
			m_pad_buttons = (m_button == NO_BUTTON) ? 0xffff : static_cast<u16>(~s_buttons[m_button].pad_button);
			return static_cast<u8>(Pad::Mode::DIGITAL);
		case 2:
			return 0x5a;
		case 3:
			return static_cast<u8>(m_pad_buttons);
		case 4:
			g_Sio0.SetAcknowledge(false);
			return static_cast<u8>(m_pad_buttons >> 8);
		default:
			g_Sio0.SetAcknowledge(false);
			return 0xff;
	}
}

bool PadDVDRemoteControl::IsCommandRejected() const
{
	return !m_digital_pad_enabled || currentCommand != Pad::Command::POLL;
}
