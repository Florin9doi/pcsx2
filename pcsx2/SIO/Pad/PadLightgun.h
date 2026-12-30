// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "SIO/Pad/PadBase.h"

#include <optional>
#include <string>
#include <utility>

/// Common part of the light guns for the controller port: buttons, aiming and the crosshair.
class PadLightgun : public PadBase
{
public:
	enum Inputs
	{
		PAD_TRIGGER,
		PAD_SHOOT_OFFSCREEN, // pulls the trigger while the gun sees no light
		PAD_A, // A of the GunCon, Start of the Hyper Blaster
		PAD_B, // B of the GunCon, the rear button of the Hyper Blaster
		PAD_RECALIBRATE, // only GunCon
		PAD_RELATIVE_LEFT,
		PAD_RELATIVE_RIGHT,
		PAD_RELATIVE_UP,
		PAD_RELATIVE_DOWN,
		LENGTH,
	};

	~PadLightgun() override;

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
	u8 GetPressure(u32 index) const override;
	bool IsAnalogLightEnabled() const override;
	bool IsAnalogLocked() const override;

	void LoadSettings(const SettingsInterface& si, const char* section) override;

	u8 SendCommandByte(u8 commandByte) override;
	bool IsCommandRejected() const override;

protected:
	/// Where the electron beam is when it draws the spot the gun points at.
	struct BeamPosition
	{
		float clock; // 54 MHz video clocks since HSYNC
		float line; // scanlines of the field since VSYNC
	};

	PadLightgun(u8 unifiedSlot, size_t ejectTicks, Pad::Mode mode);

	/// Returns nothing if the gun points beside the screen.
	std::optional<BeamPosition> GetBeamPosition() const;

	/// Returns a byte of the answer to the poll command, the first one after the acknowledge byte has index 0.
	virtual u8 Poll(u32 index, u8 commandByte) = 0;
	virtual u32 GetPollSize() const = 0;

	bool IsPressed(Inputs input) const { return (rawInputs[input] >= 128); }

private:
	std::pair<float, float> GetPointerPosition() const;
	u32 GetCursorIndex() const;
	void UpdateCursorPosition() const;

	bool m_has_relative_binds = false;
	std::string m_cursor_path;
	float m_cursor_scale = 1.0f;
	u32 m_cursor_color = 0xFFFFFF;
};

/// Namco G-Con 45 (NPC-103). It gets the timing from the video cable and sends the position with the buttons.
class PadGunCon final : public PadLightgun
{
public:
	PadGunCon(u8 unifiedSlot, size_t ejectTicks);
	~PadGunCon() override;

	Pad::ControllerType GetType() const override;
	const Pad::ControllerInfo& GetInfo() const override;
	u32 GetButtons() const override;
	bool Freeze(StateWrapper& sw) override;

	static const Pad::ControllerInfo ControllerInfo;

protected:
	u8 Poll(u32 index, u8 commandByte) override;
	u32 GetPollSize() const override;

private:
	u16 m_position_x = 0;
	u16 m_position_y = 0;
	u32 m_calibration_frame = 0; // 0 if there is no calibration shot
	u32 m_last_frame = 0;
};

/// Konami Hyper Blaster / Justifier. It only signals the light, the console has to find out where the beam was.
class PadHyperBlaster final : public PadLightgun
{
public:
	PadHyperBlaster(u8 unifiedSlot, size_t ejectTicks);
	~PadHyperBlaster() override;

	Pad::ControllerType GetType() const override;
	const Pad::ControllerInfo& GetInfo() const override;
	u32 GetButtons() const override;
	bool Freeze(StateWrapper& sw) override;

	/// Called for each scanline, and at the end of the vertical blanking.
	static void HBlankStart();
	static void VBlankEnd();

	static const Pad::ControllerInfo ControllerInfo;

protected:
	u8 Poll(u32 index, u8 commandByte) override;
	u32 GetPollSize() const override;

private:
	/// Calculates which scanlines signal light in this field. Returns false if there are none.
	bool FindLight();
	void SignalLight(u32 port) const;

	bool m_light_enabled = false;
	u32 m_first_line = 0;
	u16 m_pixel = 0;
};
