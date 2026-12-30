// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "usb-konami-handle.h"
#include "StateWrapper.h"

#include "common/Console.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

extern int usb_get_ticks_per_second();
extern s64 usb_get_clock();

namespace usb_pad
{
	void KonamiHandle::Reset(FFDevice* dev)
	{
		m_state = {};
		Refresh(dev);
	}

	void KonamiHandle::PrepareInput(KonamiHandleInput* report) const
	{
		report->header.report_id = 1;
		report->header.length = sizeof(*report);
		report->header.sequence = m_state.sequence;
		report->header.command = 0;
		if (m_state.narrow_range)
			report->steering = static_cast<s16>(report->steering * RANGE_NARROW / RANGE_WIDE);
	}

	void KonamiHandle::ProcessOutput(FFDevice* dev, std::span<const u8> packet)
	{
		KonamiHandleForce report = {};
		if (packet.size() < sizeof(report.header))
			return;
		std::memcpy(&report, packet.data(), std::min(packet.size(), sizeof(report)));

		m_state.sequence = report.header.sequence;
		switch (report.header.command)
		{
			case KH_SET_FORCE:
				if (packet.size() < sizeof(report))
					return;
				m_state.force = report;
				break;
			case KH_FORCE_ON:
				m_state.force_on = true;
				break;
			case KH_FORCE_OFF:
				m_state.force_on = false;
				break;
			case KH_RANGE_WIDE:
				m_state.narrow_range = false;
				break;
			case KH_RANGE_NARROW:
				m_state.narrow_range = true;
				break;
			case KH_RESET:
				Reset(dev);
				m_state.sequence = report.header.sequence;
				return;
			case KH_CALIBRATE:
			case KH_GET_STATUS:
			case KH_PEDAL_NORMAL:
			case KH_PEDAL_ALTERNATE:
				return;
			default:
				DevCon.Warning("Konami Handle: Unknown command %02x", report.header.command);
				return;
		}
		Refresh(dev);
	}

	void KonamiHandle::Refresh(FFDevice* dev)
	{
		if (!dev)
			return;

		const auto set_condition = [this, dev](EffectID id, int strength, int center) {
			if (!m_state.force_on || strength <= 0)
			{
				dev->DisableForce(id);
				return;
			}

			parsed_ff_data ff;
			ff.u.condition.center = center;
			ff.u.condition.deadband = 0;
			ff.u.condition.left_coeff = ff.u.condition.right_coeff = std::min(strength, 255) * 32767 / 255;
			ff.u.condition.left_saturation = ff.u.condition.right_saturation = 65535;
			if (id == EFF_SPRING)
				dev->SetSpringForce(ff);
			else
				dev->SetDamperForce(ff);
		};

		const int range = m_state.narrow_range ? RANGE_NARROW : RANGE_WIDE;
		set_condition(EFF_SPRING, m_state.force.spring_strength, std::clamp(-m_state.force.spring_center * 32767 / range, -32767, 32767));
		// The host wheel can't be made lighter than it is
		set_condition(EFF_DAMPER, m_state.force.damper_strength, 0);
	}

	void KonamiHandle::Update(FFDevice* dev)
	{
		const s64 half_ms = usb_get_clock() * 2000 / usb_get_ticks_per_second();
		const auto get_level = [half_ms](const KonamiHandleVibration& vibration) {
			if (vibration.period == 0)
				return 0.0f;
			// The reports are 8 ms apart, faster vibrations would turn into slow ones
			const u16 period = std::max<u16>(vibration.period, 64);
			return std::min<u16>(vibration.strength, 255) / 255.0f * std::sin((half_ms % period) * 2.0f * std::numbers::pi_v<float> / period);
		};

		// The shape and the strength of the vibrations need to be checked with a real wheel
		float level = 0.0f;
		if (m_state.force_on)
			level = get_level(m_state.force.road) + get_level(m_state.force.abs);

		const int new_level = static_cast<int>(std::clamp(level, -1.0f, 1.0f) * 32767.0f);
		if (new_level == m_last_level)
			return;
		m_last_level = new_level;
		if (dev)
			dev->SetConstantForce(new_level);
	}

	bool KonamiHandle::DoState(StateWrapper& sw)
	{
		sw.DoPOD(&m_state);
		return !sw.HasError();
	}
} // namespace usb_pad
