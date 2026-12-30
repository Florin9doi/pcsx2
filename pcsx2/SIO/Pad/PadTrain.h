// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "SIO/Pad/PadBase.h"

/// Taito's Densha de GO! controllers for the controller port: the ones with two handles (SLPH-00051, TCPP-20002) and with one
/// handle (TCPP-20001). They are digital controllers which send the positions of the handles as button combinations.
/// https://traincontrollerdb.marcriera.cat/hardware/tech/console_controllers/
class PadTrain final : public PadBase
{
public:
	enum Inputs
	{
		PAD_POWER, // axes, the notch follows the position
		PAD_BRAKE,
		PAD_POWER_UP, // buttons, each press moves the handle by one notch
		PAD_POWER_DOWN,
		PAD_BRAKE_UP,
		PAD_BRAKE_DOWN,
		PAD_A,
		PAD_B,
		PAD_C,
		PAD_SELECT,
		PAD_START,
		LENGTH,
	};

	PadTrain(u8 unifiedSlot, size_t ejectTicks);
	~PadTrain() override;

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

	void LoadSettings(const SettingsInterface& si, const char* section) override;
	bool Freeze(StateWrapper& sw) override;
	u8 SendCommandByte(u8 commandByte) override;
	bool IsCommandRejected() const override;

	/// Converts the position of an axis (0 to 1) to a notch (0 to notches). The old notch is kept near the border to the next one.
	static u8 AxisToNotch(float value, u8 old_notch, u8 notches);

	static const Pad::ControllerInfo ControllerInfo;

private:
	static constexpr u8 POWER_NOTCHES = 5;
	static constexpr u8 BRAKE_NOTCHES = 9; // the last one is the emergency brake

	bool IsPressed(Inputs input) const { return (rawInputs[input] >= 128); }
	void MoveAxis(Inputs input);
	void PressButton(Inputs input);

	bool m_one_handle = false;

	// Where the handles are.
	u8 m_power = 0;
	u8 m_brake = 0;

	// Where the axes were when they moved the handles.
	u8 m_power_axis = 0;
	u8 m_brake_axis = 0;
};
