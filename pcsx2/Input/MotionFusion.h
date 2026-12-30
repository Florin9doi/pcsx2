// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

/// Calculates the orientation of a controller from its gyroscope and accelerometer.
///
/// Axes as in SDL, for a controller which lies flat in front of the player: X to the right, Y up, Z towards the player.
/// The gyroscope gives the fast movements. Its error adds up, so pitch and roll slowly follow the direction of gravity.
/// There is no such reference for the yaw, it drifts and has to be recentered by whoever uses it.
class MotionFusion
{
public:
	using Vector = std::array<float, 3>;

	static constexpr float STANDARD_GRAVITY = 9.80665f;

	/// Angles in radians.
	float GetYaw() const { return m_yaw; } ///< Right is positive, wraps at +-pi.
	float GetPitch() const { return std::asin(std::clamp(-m_up[2], -1.0f, 1.0f)); } ///< Up is positive.
	float GetRoll() const ///< Right is positive.
	{
		// The part of Z keeps it stable when the controller points straight up or down.
		return -std::atan2(m_up[0], std::sqrt(m_up[1] * m_up[1] + 0.1f * m_up[2] * m_up[2]));
	}

	/// Acceleration in m/s^2, including gravity.
	void UpdateAccel(const Vector& accel, u64 timestamp_ns)
	{
		m_accel = accel;
		const float dt = GetDelta(m_accel_time, timestamp_ns);

		const float length = Length(accel);
		if (length < 1.0f)
			return;

		const Vector up = {accel[0] / length, accel[1] / length, accel[2] / length};
		if (!m_has_up)
		{
			m_up = up;
			m_has_up = true;
			return;
		}

		// Trust it less while the controller is being accelerated by the player.
		const float error = std::abs(length / STANDARD_GRAVITY - 1.0f);
		const float weight = std::max(0.0f, 1.0f - error * 4.0f) * (1.0f - std::exp(-dt / GRAVITY_TIME));
		for (u32 i = 0; i < 3; i++)
			m_up[i] += (up[i] - m_up[i]) * weight;
		Normalize(m_up);
	}

	/// Angular velocity in rad/s, counter-clockwise around the axes is positive.
	void UpdateGyro(const Vector& gyro, u64 timestamp_ns)
	{
		const float dt = GetDelta(m_gyro_time, timestamp_ns);
		UpdateBias(gyro, dt);

		const Vector w = {gyro[0] - m_bias[0], gyro[1] - m_bias[1], gyro[2] - m_bias[2]};
		m_gyro = w;
		if (!m_has_up)
			return;

		// The rotation around the vertical axis of the world, however the controller is held.
		constexpr float pi = std::numbers::pi_v<float>;
		m_yaw -= (w[0] * m_up[0] + w[1] * m_up[1] + w[2] * m_up[2]) * dt;
		if (m_yaw > pi)
			m_yaw -= 2.0f * pi;
		else if (m_yaw < -pi)
			m_yaw += 2.0f * pi;

		// A direction which is fixed in the world turns the other way as seen from the controller.
		const Vector up = m_up;
		m_up[0] += (up[1] * w[2] - up[2] * w[1]) * dt;
		m_up[1] += (up[2] * w[0] - up[0] * w[2]) * dt;
		m_up[2] += (up[0] * w[1] - up[1] * w[0]) * dt;
		Normalize(m_up);
	}

	const Vector& GetAccel() const { return m_accel; }
	const Vector& GetGyro() const { return m_gyro; } ///< Without the constant error.

private:
	static constexpr float GRAVITY_TIME = 1.0f; // seconds
	static constexpr float STILL_TIME = 1.0f; // seconds
	static constexpr float STILL_RANGE = 0.02f; // rad/s, about 1 degree per second
	static constexpr float MAX_BIAS = 0.09f; // rad/s, about 5 degrees per second

	static float Length(const Vector& v) { return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }

	static void Normalize(Vector& v)
	{
		const float length = Length(v);
		if (length > 0.001f)
			v = {v[0] / length, v[1] / length, v[2] / length};
	}

	/// Seconds since the last sample. Capped, so the controller doesn't jump after a pause.
	static float GetDelta(u64& last, u64 now)
	{
		const float dt = (last != 0 && now > last) ? std::min(static_cast<float>(now - last) * 1e-9f, 0.1f) : 0.0f;
		last = now;
		return dt;
	}

	/// Whatever the gyroscope reports while nobody moves the controller is its error.
	void UpdateBias(const Vector& gyro, float dt)
	{
		if (m_still_time == 0.0f)
		{
			m_still_min = m_still_max = gyro;
			m_still_sum = {};
		}
		m_still_time += dt;
		bool still = true;
		for (u32 i = 0; i < 3; i++)
		{
			m_still_min[i] = std::min(m_still_min[i], gyro[i]);
			m_still_max[i] = std::max(m_still_max[i], gyro[i]);
			m_still_sum[i] += gyro[i] * dt;
			still &= (m_still_max[i] - m_still_min[i]) < STILL_RANGE && std::abs(gyro[i]) < MAX_BIAS;
		}
		if (!still)
		{
			m_still_time = 0.0f;
		}
		else if (m_still_time >= STILL_TIME)
		{
			for (u32 i = 0; i < 3; i++)
				m_bias[i] = m_still_sum[i] / m_still_time;
			m_still_time = 0.0f;
		}
	}

	Vector m_accel = {};
	Vector m_gyro = {};
	Vector m_up = {0.0f, 1.0f, 0.0f}; // direction of the sky as seen from the controller
	Vector m_bias = {};
	Vector m_still_min = {}, m_still_max = {}, m_still_sum = {};
	float m_still_time = 0.0f;
	float m_yaw = 0.0f;
	u64 m_accel_time = 0;
	u64 m_gyro_time = 0;
	bool m_has_up = false;
};
