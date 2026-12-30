// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "SIO/Pad/PadBase.h"

/// DVD remote control (SCPH-10150) with its infrared receiver (SCPH-10160) in the controller port. The receiver also works as a
/// digital controller. Consoles from SCPH-50000 on have a built-in receiver, which is read through the CDVD controller instead.
class PadDVDRemoteControl final : public PadBase
{
public:
	enum Inputs
	{
		PAD_OPENCLOSE,
		PAD_RESET,
		PAD_AUDIO,
		PAD_SHUFFLE,
		PAD_BTN_1,
		PAD_BTN_2,
		PAD_BTN_3,
		PAD_ANGLE,
		PAD_PROGRAM,
		PAD_BTN_4,
		PAD_BTN_5,
		PAD_BTN_6,
		PAD_SUBTITLE,
		PAD_REPEAT,
		PAD_BTN_7,
		PAD_BTN_8,
		PAD_BTN_9,
		PAD_SLOW_DOWN,
		PAD_SLOW_UP,
		PAD_CLEAR,
		PAD_BTN_0,
		PAD_TIME,
		PAD_SCAN_DOWN,
		PAD_SCAN_UP,
		PAD_PREV,
		PAD_NEXT,
		PAD_A_B,
		PAD_PLAY,
		PAD_PAUSE,
		PAD_STOP,
		PAD_DISPLAY,
		PAD_TOP_MENU,
		PAD_MENU,
		PAD_RETURN,
		PAD_TRIANGLE,
		PAD_UP,
		PAD_CIRCLE,
		PAD_LEFT,
		PAD_ENTER,
		PAD_RIGHT,
		PAD_SQUARE,
		PAD_DOWN,
		PAD_CROSS,
		PAD_L1,
		PAD_L3,
		PAD_R3,
		PAD_R1,
		PAD_L2,
		PAD_SELECT,
		PAD_START,
		PAD_R2,
		LENGTH,
	};

	/// Answer of both receivers.
#pragma pack(push, 1)
	struct InfraredData
	{
		u8 bits; // length of the received code, 0 if there is none
		u8 code[3]; // the first received bit is the highest one, 12 bits device and 8 bits command
	};
#pragma pack(pop)
	static_assert(sizeof(InfraredData) == 4);

	PadDVDRemoteControl(u8 unifiedSlot, size_t ejectTicks);
	~PadDVDRemoteControl() override;

	Pad::ControllerType GetType() const override;
	const Pad::ControllerInfo& GetInfo() const override;
	void Set(u32 index, float value) override;
	void SetRawAnalogs(const std::tuple<u8, u8> left, const std::tuple<u8, u8> right) override;
	void SetRawPressureButton(u32 index, const std::tuple<bool, u8> value) override;
	void SetAxisScale(float deadzone, float scale) override;
	void SetDiagonalScaleCorrection(bool enabled) override;
	float GetVibrationScale(u32 motor) const override;
	void SetVibrationScale(u32 motor, float scale) override;
	float GetPressureModifier() const override;
	void SetPressureModifier(float mod) override;
	void SetButtonDeadzone(float deadzone) override;
	void SetAnalogInvertL(bool x, bool y) override;
	void SetAnalogInvertR(bool x, bool y) override;
	float GetEffectiveInput(u32 index) const override;
	u8 GetRawInput(u32 index) const override;
	std::tuple<u8, u8> GetRawLeftAnalog() const override;
	std::tuple<u8, u8> GetRawRightAnalog() const override;
	u32 GetButtons() const override;
	u8 GetPressure(u32 index) const override;
	bool IsAnalogLightEnabled() const override;
	bool IsAnalogLocked() const override;

	bool Freeze(StateWrapper& sw) override;
	u8 SendCommandByte(u8 commandByte) override;
	bool IsCommandRejected() const override;

	/// SIO2 command for the infrared receiver (address 61h). Gets the bytes after the address.
	u8 SendInfraredCommandByte(u8 commandByte);

	/// Returns what the receiver sees now.
	InfraredData GetInfraredData() const;

	/// Returns the first remote control of the controller ports, or nullptr.
	static PadDVDRemoteControl* Find();

	static const Pad::ControllerInfo ControllerInfo;

private:
	static constexpr u32 NO_BUTTON = LENGTH;

	bool m_digital_pad_enabled = true;
	u8 m_infrared_command = 0;
	InfraredData m_infrared_data = {};
	u16 m_pad_buttons = 0xffff;

	// The remote control only sends one button at a time.
	u32 m_button = NO_BUTTON;
	u32 m_button_frame = 0;
};
