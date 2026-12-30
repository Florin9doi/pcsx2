// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "USB/usb-printer/printer-page.h"
#include "USB/usb-printer/printer-protocol.h"

#include <array>

namespace usb_printer
{
	/// Epson ESC/P2 raster graphics, drawn as they arrive.
	class EscP2
	{
	public:
		EscP2(EpsonHead head, u32 png_dpi);

		void Write(const u8* data, size_t size);
		/// The job is complete.
		void End();
		/// Forgets the current job.
		void Reset();
		void DoState(StateWrapper& sw);
		/// The host wants the status without asking for it each time.
		bool IsStatusEnabled() const { return m_status_enabled; }

	private:
		// These return the size of the command, or 0 if it isn't complete.
		size_t Run(const u8* p, size_t size);
		size_t RunRemote(const u8* p, size_t size);
		size_t RunRaster(const u8* p, size_t size);
		size_t RunOldRaster(const u8* p, size_t size);

		void RunExtended(u8 command, const u8* p, u32 size);
		void Draw(u8 color, u32 bits, u32 row_size, u32 rows, s32 row_distance);
		void ResetSettings();
		void EndPage();
		s32 GetHeadY() const;
		s32 GetHeadX() const;

		const EpsonHead m_head;
		const u32 m_png_dpi;

		std::vector<u8> m_buffer;
		size_t m_pos = 0;
		bool m_remote = false;
		bool m_status_enabled = false;

		s32 m_page_units = 360; // per inch
		s32 m_vertical_units = 360;
		s32 m_horizontal_units = 360;
		s32 m_dpi_x = 360;
		s32 m_nozzle_dpi = 360;
		s32 m_paper_width = 0; // page units
		s32 m_paper_height = 0;
		s32 m_top = 0; // margins, they can be outside of the paper
		s32 m_bottom = 0;
		s32 m_x = 0; // horizontal units
		s32 m_y = 0; // vertical units
		u8 m_color = 0;
		bool m_microweave = false;

		bool m_in_page = false; // also when the page can't be saved
		s32 m_above = 0; // dots kept above the edge of the paper
		std::vector<u8> m_dots;
		InkPage m_page;
	};
} // namespace usb_printer
