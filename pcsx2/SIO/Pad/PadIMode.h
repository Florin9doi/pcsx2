// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "SIO/IMode/IModePhone.h"
#include "SIO/Pad/PadBase.h"

#include <span>

// The i-mode adaptor (SCPH-10180), a cable which connects a mobile phone to a controller port. It is not a pad: it only
// answers to its own address (41h), so games see an empty port when they look for a controller. This class handles the
// port commands, everything behind them is in SIO/IMode.
class PadIMode final : public PadBase
{
public:
	PadIMode(u8 unifiedSlot);
	~PadIMode() override;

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

	/// Never answers, pads are addressed differently.
	u8 SendCommandByte(u8 commandByte) override;

	/// Handles a whole command, including the leading 41h. The response has the same length.
	void Transact(std::span<const u8> command, std::span<u8> response);

	static const Pad::ControllerInfo ControllerInfo;

private:
	void ExchangeMessage(std::span<const u8> command, std::span<u8> response, size_t offset, size_t capacity,
		size_t checksum_start);

	IMode::Phone m_phone;
};
