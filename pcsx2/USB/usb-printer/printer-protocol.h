// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <deque>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

class StateWrapper;

namespace usb_printer
{
	/// Dye sublimation printers print the image as it is, so the games ask for its size.
	struct SonyPaper
	{
		u16 dpi;
		u16 max_width; // the largest printable size, in dots
		u16 max_height;
		u16 width; // of the paper in the printer, in dots
		u16 height;
		u8 size_code;
		u8 type_code;
	};

	enum class EpsonHead
	{
		SixColors, // PM-880C
		StackedColors, // Stylus C86
		RedBlue, // PictureMate
	};

	/// What the printer does with the data from the bulk endpoints.
	class PrinterProtocol
	{
	public:
		virtual ~PrinterProtocol() = default;

		/// Data from the host.
		virtual void Write(const u8* data, u32 size) = 0;
		/// Forgets the current job, for a reset of the bus or the printer.
		virtual void Reset();
		virtual void DoState(StateWrapper& sw);

		/// Data for the host. Returns -1 if there isn't any (NAK).
		s32 Read(u8* data, u32 size);

	protected:
		/// Queues an answer. The host gets each of them as one transfer.
		void Reply(const void* data, size_t size);
		void Reply(std::string_view data) { Reply(data.data(), data.size()); }
		void ClearReplies();
		/// The status of printers which send it without being asked. False if this one doesn't.
		virtual bool GetIdleStatus(std::vector<u8>& status) { return false; }

	private:
		std::deque<std::vector<u8>> m_replies;
		u32 m_reply_pos = 0;
	};

	/// Canon BJL and BJ raster.
	std::unique_ptr<PrinterProtocol> CreateCanonProtocol();
	/// Sony DPP ("SONY-Original").
	std::unique_ptr<PrinterProtocol> CreateSonyProtocol(const SonyPaper& paper);
	/// Epson ESC/P2, in IEEE 1284.4 packets or plain. png_dpi: resolution of the saved pages.
	std::unique_ptr<PrinterProtocol> CreateEpsonProtocol(EpsonHead head, std::string device_id, u32 png_dpi);
} // namespace usb_printer
