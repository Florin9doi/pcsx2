// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "usb-sidewinder-ffw.h"

#include "common/Console.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

extern int usb_get_ticks_per_second();
extern s64 usb_get_clock();

namespace usb_pad
{
	static constexpr u16 SIDEWINDER_RAM_POOL_SIZE = 0x0800; // needs to be checked with a real wheel
	static constexpr u16 SIDEWINDER_BLOCK_SIZE = 0x20;

	static s64 GetTimeInMs(s64 ticks)
	{
		return ticks * 1000 / usb_get_ticks_per_second();
	}

	// The report descriptor allows up to 7fff, Shutokou Battle 0 sends ffff
	static bool IsInfinite(const SideWinderSetEffect& params)
	{
		return params.duration == 0 || params.duration >= 0x7fff;
	}

	bool SideWinderForceFeedback::IsCondition(SideWinderEffectType type)
	{
		return type == SW_EFFECT_SPRING || type == SW_EFFECT_DAMPER || type == SW_EFFECT_FRICTION;
	}

	void SideWinderForceFeedback::Reset(FFDevice* dev)
	{
		m_state = {.device_gain = 255};
		Refresh(dev);
	}

	void SideWinderForceFeedback::Refresh(FFDevice* dev)
	{
		if (dev)
		{
			dev->DisableForce(EFF_CONSTANT);
			UpdateCondition(dev, SW_EFFECT_SPRING);
			UpdateCondition(dev, SW_EFFECT_DAMPER);
			UpdateCondition(dev, SW_EFFECT_FRICTION);
		}
		m_last_level = 0;
	}

	void SideWinderForceFeedback::StopAll(FFDevice* dev)
	{
		for (Effect& effect : m_state.effects)
			effect.playing = false;
		Refresh(dev);
	}

	void SideWinderForceFeedback::CreateEffect(const SideWinderFeatureReport& report)
	{
		m_state.loaded_block = 0;
		if (report.create_effect.type == SW_EFFECT_NONE || report.create_effect.type >= SW_EFFECT_COUNT)
			return;

		for (u32 i = 0; i < SIDEWINDER_MAX_EFFECTS; i++)
		{
			Effect& effect = m_state.effects[i];
			if (effect.type != SW_EFFECT_NONE)
				continue;

			effect = {};
			effect.type = static_cast<SideWinderEffectType>(report.create_effect.type);
			effect.params.gain = 255;
			m_state.loaded_block = static_cast<u8>(i + 1);
			break;
		}
	}

	u32 SideWinderForceFeedback::GetFeatureReport(u8 report_id, SideWinderFeatureReport* report) const
	{
		*report = {};
		report->report_id = report_id;
		switch (report_id)
		{
			case SW_FEATURE_BLOCK_LOAD:
			{
				const u32 used = static_cast<u32>(std::count_if(std::begin(m_state.effects), std::end(m_state.effects),
					[](const Effect& effect) { return effect.type != SW_EFFECT_NONE; }));
				report->block_load.block = m_state.loaded_block;
				report->block_load.status = m_state.loaded_block ? report->block_load.SUCCESS :
										  (used == SIDEWINDER_MAX_EFFECTS) ? report->block_load.FULL : report->block_load.FAILED;
				report->block_load.ram_pool_available = static_cast<u16>(SIDEWINDER_RAM_POOL_SIZE - used * SIDEWINDER_BLOCK_SIZE);
				return sizeof(*report);
			}

			case SW_FEATURE_POOL:
				report->pool.ram_pool_size = SIDEWINDER_RAM_POOL_SIZE;
				report->pool.max_simultaneous_effects = SIDEWINDER_MAX_EFFECTS;
				report->pool.device_managed_pool = 1;
				return sizeof(*report);

			default:
				return 0;
		}
	}

	void SideWinderForceFeedback::ProcessOutput(FFDevice* dev, std::span<const u8> packet)
	{
		SideWinderOutputReport report = {};
		if (packet.empty())
			return;
		std::memcpy(&report, packet.data(), std::min(packet.size(), sizeof(report)));

		switch (report.report_id)
		{
			case SW_OUT_DEVICE_CONTROL:
				switch (report.device_control)
				{
					case SideWinderDeviceControl::EnableActuators:
						m_state.actuators_disabled = false;
						break;
					case SideWinderDeviceControl::DisableActuators:
						m_state.actuators_disabled = true;
						break;
					case SideWinderDeviceControl::StopAllEffects:
						StopAll(dev);
						return;
					case SideWinderDeviceControl::Reset:
						Reset(dev);
						return;
					case SideWinderDeviceControl::Pause:
						m_state.paused = true;
						break;
					case SideWinderDeviceControl::Continue:
						m_state.paused = false;
						break;
				}
				Refresh(dev);
				return;

			case SW_OUT_DEVICE_GAIN:
				m_state.device_gain = report.device_gain;
				Refresh(dev);
				return;

			case SW_OUT_DOWNLOAD_SAMPLE:
				return;

			default:
				break;
		}

		if (report.block == 0 || report.block > SIDEWINDER_MAX_EFFECTS)
		{
			DevCon.Warning("SideWinder: Report %u for invalid effect %u", report.report_id, report.block);
			return;
		}

		Effect& effect = m_state.effects[report.block - 1];
		const SideWinderEffectType old_type = effect.type;
		switch (report.report_id)
		{
			case SW_OUT_SET_EFFECT:
				effect.params = report.effect;
				if (report.effect.type != SW_EFFECT_NONE && report.effect.type < SW_EFFECT_COUNT)
					effect.type = static_cast<SideWinderEffectType>(report.effect.type);
				break;
			case SW_OUT_SET_ENVELOPE:
				effect.envelope = report.envelope;
				break;
			case SW_OUT_SET_CONDITION:
				// The wheel has only one axis
				if (report.condition.axis != 0)
					return;
				effect.condition = report.condition;
				break;
			case SW_OUT_SET_PERIODIC:
				effect.periodic = report.periodic;
				break;
			case SW_OUT_SET_CONSTANT:
				effect.constant = report.constant;
				break;
			case SW_OUT_SET_RAMP:
				effect.ramp = report.ramp;
				break;
			case SW_OUT_EFFECT_OPERATION:
				if (report.operation.operation == SideWinderEffectOperation::START_SOLO)
					StopAll(dev);
				effect.playing = (report.operation.operation != SideWinderEffectOperation::STOP);
				effect.loop_count = report.operation.loop_count;
				effect.start_time = usb_get_clock();
				break;
			case SW_OUT_BLOCK_FREE:
				effect = {};
				break;
			default:
				DevCon.Warning("SideWinder: Unsupported report %u", report.report_id);
				return;
		}

		if (IsCondition(old_type))
			UpdateCondition(dev, old_type);
		if (effect.type != old_type && IsCondition(effect.type))
			UpdateCondition(dev, effect.type);
	}

	void SideWinderForceFeedback::UpdateCondition(FFDevice* dev, SideWinderEffectType type)
	{
		if (!dev)
			return;

		// The host device has one effect of each type, so the strongest one is used.
		const Effect* active = nullptr;
		if (!m_state.actuators_disabled && !m_state.paused)
		{
			const auto strength = [](const Effect& effect) {
				return effect.params.gain * std::max(std::abs(effect.condition.positive_coefficient), std::abs(effect.condition.negative_coefficient));
			};
			for (const Effect& effect : m_state.effects)
			{
				if (effect.playing && effect.type == type && (!active || strength(effect) > strength(*active)))
					active = &effect;
			}
		}

		if (!active)
		{
			dev->DisableForce((type == SW_EFFECT_SPRING) ? EFF_SPRING : (type == SW_EFFECT_DAMPER) ? EFF_DAMPER : EFF_FRICTION);
			return;
		}

		const int gain = active->params.gain * m_state.device_gain;
		const auto coefficient = [gain](s8 value) { return value * 32767 / 128 * (gain / 255) / 255; };
		// 0 would switch the force off, but not all drivers set the saturation.
		const auto saturation = [](u8 value) { return value ? value * 65535 / 255 : 65535; };

		parsed_ff_data ff;
		ff.u.condition.center = active->condition.center * 32767 / 128;
		ff.u.condition.deadband = active->condition.dead_band * 65535 / 255;
		ff.u.condition.left_coeff = coefficient(active->condition.negative_coefficient);
		ff.u.condition.right_coeff = coefficient(active->condition.positive_coefficient);
		ff.u.condition.left_saturation = saturation(active->condition.negative_saturation);
		ff.u.condition.right_saturation = saturation(active->condition.positive_saturation);
		if (type == SW_EFFECT_SPRING)
			dev->SetSpringForce(ff);
		else if (type == SW_EFFECT_DAMPER)
			dev->SetDamperForce(ff);
		else
			dev->SetFrictionForce(ff);
	}

	float SideWinderForceFeedback::GetLevel(const Effect& effect, s64 elapsed_ms) const
	{
		const bool infinite = IsInfinite(effect.params);
		const float duration = static_cast<float>(effect.params.duration);
		const float elapsed = infinite ? static_cast<float>(elapsed_ms) : static_cast<float>(elapsed_ms % effect.params.duration);

		float magnitude = 0.0f;
		float offset = 0.0f;
		float wave = 1.0f;
		switch (effect.type)
		{
			case SW_EFFECT_CONSTANT:
				magnitude = effect.constant.magnitude / 255.0f;
				break;

			case SW_EFFECT_RAMP:
			{
				const float position = infinite ? 0.0f : elapsed / duration;
				magnitude = (effect.ramp.start + (effect.ramp.end - effect.ramp.start) * position) / 128.0f;
				break;
			}

			case SW_EFFECT_SQUARE:
			case SW_EFFECT_SINE:
			case SW_EFFECT_TRIANGLE:
			case SW_EFFECT_SAWTOOTH_UP:
			case SW_EFFECT_SAWTOOTH_DOWN:
			{
				magnitude = effect.periodic.magnitude / 255.0f;
				offset = effect.periodic.offset / 128.0f;

				float integral;
				const float t = std::modf(elapsed / std::max<u16>(effect.periodic.period, 1) + effect.periodic.phase / 256.0f, &integral);
				if (effect.type == SW_EFFECT_SQUARE)
					wave = (t < 0.5f) ? 1.0f : -1.0f;
				else if (effect.type == SW_EFFECT_SINE)
					wave = std::sin(t * 2.0f * std::numbers::pi_v<float>);
				else if (effect.type == SW_EFFECT_TRIANGLE)
					wave = 1.0f - 4.0f * std::abs(t - 0.5f);
				else
					wave = (effect.type == SW_EFFECT_SAWTOOTH_UP) ? (2.0f * t - 1.0f) : (1.0f - 2.0f * t);
				break;
			}

			default:
				return 0.0f;
		}

		// The envelope replaces the magnitude at the start and the end
		const auto blend = [&](u8 level, float position) {
			magnitude = std::copysign(level / 255.0f + (std::abs(magnitude) - level / 255.0f) * position, magnitude);
		};
		if (elapsed < effect.envelope.attack_time)
			blend(effect.envelope.attack_level, elapsed / effect.envelope.attack_time);
		else if (!infinite && duration - elapsed < effect.envelope.fade_time)
			blend(effect.envelope.fade_level, (duration - elapsed) / effect.envelope.fade_time);

		// Forces from the front or the back can't be felt
		const float direction = effect.params.use_direction ? std::sin(effect.params.direction_x * 2.0f * std::numbers::pi_v<float> / 256.0f) : 1.0f;
		return (magnitude * wave + offset) * direction * (effect.params.gain / 255.0f);
	}

	void SideWinderForceFeedback::Update(FFDevice* dev)
	{
		const s64 now = usb_get_clock();
		float level = 0.0f;
		for (Effect& effect : m_state.effects)
		{
			if (!effect.playing)
				continue;

			// The clock can restart
			if (now < effect.start_time)
				effect.start_time = now;

			const s64 elapsed = GetTimeInMs(now - effect.start_time) - effect.params.start_delay;
			if (elapsed < 0)
				continue;

			const bool infinite = (IsInfinite(effect.params) || effect.loop_count == 255);
			if (!infinite && elapsed >= static_cast<s64>(effect.params.duration) * std::max<u8>(effect.loop_count, 1))
			{
				effect.playing = false;
				if (IsCondition(effect.type))
					UpdateCondition(dev, effect.type);
				continue;
			}

			level += GetLevel(effect, elapsed);
		}

		if (m_state.actuators_disabled || m_state.paused)
			level = 0.0f;

		// The direction needs to be checked with a real wheel
		const int new_level = static_cast<int>(std::clamp(level * m_state.device_gain / 255.0f, -1.0f, 1.0f) * 32767.0f);
		if (new_level == m_last_level)
			return;
		m_last_level = new_level;
		if (dev)
			dev->SetConstantForce(new_level);
	}
} // namespace usb_pad
