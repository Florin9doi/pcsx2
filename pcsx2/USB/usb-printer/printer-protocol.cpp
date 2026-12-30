// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/printer-protocol.h"

#include "StateWrapper.h"

#include <algorithm>
#include <cstring>

namespace usb_printer
{
	void PrinterProtocol::Reset()
	{
		ClearReplies();
	}

	void PrinterProtocol::ClearReplies()
	{
		m_replies.clear();
		m_reply_pos = 0;
	}

	void PrinterProtocol::Reply(const void* data, size_t size)
	{
		const u8* bytes = static_cast<const u8*>(data);
		m_replies.emplace_back(bytes, bytes + size);
	}

	s32 PrinterProtocol::Read(u8* data, u32 size)
	{
		if (m_replies.empty())
		{
			std::vector<u8> status;
			if (!GetIdleStatus(status))
				return -1;
			m_replies.push_back(std::move(status));
		}

		const std::vector<u8>& reply = m_replies.front();
		const u32 count = std::min(size, static_cast<u32>(reply.size()) - m_reply_pos);
		std::memcpy(data, reply.data() + m_reply_pos, count);
		m_reply_pos += count;
		if (m_reply_pos == reply.size())
		{
			m_replies.pop_front();
			m_reply_pos = 0;
		}
		return static_cast<s32>(count);
	}

	void PrinterProtocol::DoState(StateWrapper& sw)
	{
		u32 count = static_cast<u32>(m_replies.size());
		sw.Do(&count);
		if (sw.IsReading())
			m_replies.clear();
		for (u32 i = 0; i < count && !sw.HasError(); i++)
		{
			if (sw.IsReading())
				m_replies.emplace_back();
			sw.Do(&m_replies[i]);
		}
		sw.Do(&m_reply_pos);
	}
} // namespace usb_printer
