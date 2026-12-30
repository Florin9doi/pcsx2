// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/FileSystem.h"
#include "common/Pcsx2Defs.h"

#include <zlib.h>

#include <array>
#include <deque>
#include <string>
#include <vector>

namespace usb_printer
{
	/// Writes a printed page to a PNG in the snapshots directory. The rows are compressed and written as they
	/// come, the height only has to be known at the end.
	class PageWriter
	{
	public:
		~PageWriter();

		bool Open(u32 width, u32 dpi_x, u32 dpi_y);
		/// width * 3 bytes, RGB.
		void Row(const u8* rgb);
		void BlankRows(u32 count);
		/// The page is complete.
		void Close();
		/// Deletes a page which isn't complete.
		void Cancel();

		bool IsOpen() const { return static_cast<bool>(m_file); }
		u32 GetRows() const { return m_rows; }

	private:
		void Write(const void* data, size_t size);
		void Chunk(const char* type, const u8* data, u32 size);
		void WriteHeader(u32 height);
		void Deflate(const u8* data, size_t size, int flush);
		void End();

		FileSystem::ManagedCFilePtr m_file;
		std::string m_path;
		u32 m_width = 0;
		u32 m_rows = 0;
		bool m_error = false;
		z_stream m_zlib = {};
		std::vector<u8> m_out;
		std::vector<u8> m_line;
	};

	/// How much a dot covers the paper, in cyan, magenta, yellow and black. 256 is all of its pixel.
	struct Ink
	{
		u16 cmyk[4];
	};

	/// A page of ink dots. The dots are scaled down to the resolution of the PNG when they are drawn, and only the
	/// rows which can still change are kept in memory.
	class InkPage
	{
	public:
		/// The size is in dots, a height of 0 means that it isn't known.
		/// dot_gain: a drop covers more than its pixel, so the printer drivers make the picture lighter. The light is
		/// raised to this power, 1 is no gain.
		void Begin(u32 width, u32 height, u32 dpi_x, u32 dpi_y, u32 png_dpi, float dot_gain);
		/// Draws a row of dots with 1 or 2 bits each. level_scale: how much of the ink is used for each value (of 256).
		void Draw(s32 x, s32 y, const u8* data, u32 size, u32 bits, const Ink& ink, const u16 (&level_scale)[4]);
		/// The rows before this one don't change any more.
		void FinishRows(s32 y);
		void End();
		void Cancel();

		bool IsOpen() const { return m_writer.IsOpen(); }

	private:
		void WriteRow();

		PageWriter m_writer;
		u32 m_scale_x = 1;
		u32 m_scale_y = 1;
		u32 m_width = 0; // of the PNG
		u32 m_height = 0;
		u32 m_lost_rows = 0;
		std::deque<std::vector<u32>> m_rows; // from m_writer.GetRows() on, 4 values per pixel
		std::vector<u8> m_rgb;
		std::array<float, 257> m_light = {}; // of the paper, by the amount of ink
	};
} // namespace usb_printer
