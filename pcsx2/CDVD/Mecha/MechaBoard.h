// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Types.h"

#include <cstring>
#include <deque>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

namespace Mecha
{
	class RTCEEPROM;

	// Save states of the MechaCon: a plain byte stream, so the boards also build without PCSX2 (the runners in
	// devtools). Loading past the end or a wrong marker sets the error and reads zeros.
	class StateStream
	{
	public:
		// Writes into `out`.
		explicit StateStream(std::vector<u8>* out)
			: m_out(out)
		{
		}
		// Reads from `data`.
		StateStream(const u8* data, size_t size)
			: m_in(data)
			, m_size(size)
		{
		}

		bool IsLoading() const { return m_out == nullptr; }
		bool HasError() const { return m_error; }

		void DoBytes(void* data, size_t size)
		{
			if (m_out)
			{
				const u8* p = static_cast<const u8*>(data);
				m_out->insert(m_out->end(), p, p + size);
			}
			else if (m_error || size > m_size - m_pos)
			{
				m_error = true;
				std::memset(data, 0, size);
			}
			else
			{
				std::memcpy(data, m_in + m_pos, size);
				m_pos += size;
			}
		}

		template <typename T>
		void Do(T& value)
		{
			static_assert(std::is_trivially_copyable_v<T>);
			DoBytes(&value, sizeof(T));
		}

		template <typename T>
		void Do(std::vector<T>& v) { DoContainer(v); }
		template <typename T>
		void Do(std::deque<T>& v) { DoContainer(v); }
		void Do(std::string& v) { DoContainer(v); }

		template <typename K, typename V>
		void Do(std::map<K, V>& m)
		{
			u32 count = static_cast<u32>(m.size());
			Do(count);
			if (IsLoading())
			{
				m.clear();
				for (u32 i = 0; i < count && !m_error; i++)
				{
					K k;
					V v;
					Do(k);
					Do(v);
					m.emplace(k, v);
				}
			}
			else
			{
				for (auto& [k, v] : m)
				{
					K key = k;
					Do(key);
					Do(v);
				}
			}
		}

		// Catches a stream that is out of step with the code reading it.
		void Marker(u32 tag)
		{
			u32 value = tag;
			Do(value);
			if (value != tag)
				m_error = true;
		}

	private:
		template <typename C>
		void DoContainer(C& c)
		{
			u32 count = static_cast<u32>(c.size());
			Do(count);
			if (IsLoading())
			{
				if (count > (16u << 20) || m_error)
				{
					m_error = true;
					count = 0;
				}
				c.resize(count);
			}
			for (auto& x : c)
				Do(x);
		}

		std::vector<u8>* m_out = nullptr;
		const u8* m_in = nullptr;
		size_t m_size = 0;
		size_t m_pos = 0;
		bool m_error = false;
	};

	// What MechaLLE needs of a MechaCon board: the Dragon (5.xx/6.xx) or the SPC970 boards (CXP, 1.xx-3.xx).
	class Board
	{
	public:
		virtual ~Board() = default;

		// Resets the board and runs it until the firmware answers S-commands.
		virtual void Start() = 0;

		// Factory test mode: the test pin is low at reset, the firmware then also answers its test protocol on the
		// UART (logged as "MechaCon UART:"). Takes effect at the next Reset()/Start().
		virtual void SetTestMode(bool test) = 0;

		// Bytes typed into the RX side of the factory test UART, the replies are logged a line at a time.
		virtual void UARTReceive(const u8* data, size_t size) = 0;

		// CPU cycles per second.
		virtual u32 GetClock() const = 0;
		virtual void Run(u32 cycles) = 0;
		virtual bool HasCrashed() const = 0;

		// Host (IOP) side of the S-command interface, registers 0x16-0x18 at 0x1F402000. Status: bit 7 no
		// result, bit 6 busy, bit 3 no parameters.
		virtual void HostWriteSCommand(u8 cmd) = 0;
		virtual void HostWriteSParam(u8 value) = 0;
		virtual u8 HostReadSResult() = 0;
		virtual u8 HostReadSStatus() const = 0;
		virtual void HostResetSResult() = 0;
		// Runs until the current S-command is finished, at most `max_cycles`. Returns false on a timeout.
		virtual bool RunUntilSCommandDone(u32 max_cycles) = 0;

		// The EEPROM (1 KB), stored in the NVM file by the caller.
		virtual void SetEEPROM(const u8* data) = 0;
		virtual void GetEEPROM(u8* data) const = 0;
		virtual bool IsEEPROMDirty() const = 0;
		virtual void ClearEEPROMDirty() = 0;
		// The RTC (its rtc_read/rtc_write let the caller keep the time).
		virtual RTCEEPROM& GetRTCEEPROM() = 0;

		// Saves or loads everything but the ROM, the EEPROM (it stays in the NVM file) and the settings made before
		// Start (key store, PSX). A failed load leaves the board in an undefined state: check s.HasError().
		virtual void DoState(StateStream& s) = 0;
	};
} // namespace Mecha
