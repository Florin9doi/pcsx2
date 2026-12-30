// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-printer/printer-page.h"

#include "Config.h"
#include "Host.h"
#include "IconsFontAwesome.h"

#include "common/Console.h"
#include "common/Path.h"

#include "fmt/format.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ctime>

namespace usb_printer
{
	static constexpr size_t PNG_BUFFER_SIZE = 64 * 1024;

	static void PutBE32(u8* p, u32 value)
	{
		p[0] = static_cast<u8>(value >> 24);
		p[1] = static_cast<u8>(value >> 16);
		p[2] = static_cast<u8>(value >> 8);
		p[3] = static_cast<u8>(value);
	}

	PageWriter::~PageWriter()
	{
		Cancel();
	}

	bool PageWriter::Open(u32 width, u32 dpi_x, u32 dpi_y)
	{
		Cancel();

		const std::time_t now = std::time(nullptr);
		char name[64];
		std::strftime(name, sizeof(name), "print_%Y_%m_%d_%H_%M_%S", std::localtime(&now));
		m_path = Path::Combine(EmuFolders::Snapshots, fmt::format("{}.png", name));
		for (u32 i = 2; FileSystem::FileExists(m_path.c_str()); i++)
			m_path = Path::Combine(EmuFolders::Snapshots, fmt::format("{}_{}.png", name, i));

		m_file = FileSystem::OpenManagedCFile(m_path.c_str(), "wb");
		if (!m_file)
		{
			Host::AddIconOSDMessage("USBPrinter", ICON_FA_TRIANGLE_EXCLAMATION,
				fmt::format(TRANSLATE_FS("USB", "Failed to open '{}' for printing."), m_path), Host::OSD_ERROR_DURATION);
			return false;
		}

		m_zlib = {};
		if (deflateInit(&m_zlib, Z_DEFAULT_COMPRESSION) != Z_OK)
		{
			m_file.reset();
			FileSystem::DeleteFilePath(m_path.c_str());
			return false;
		}

		Host::AddIconOSDMessage("USBPrinter", ICON_FA_PRINT,
			fmt::format(TRANSLATE_FS("USB", "Printing to '{}'..."), Path::GetFileName(m_path)), Host::OSD_INFO_DURATION);

		m_width = width;
		m_rows = 0;
		m_error = false;
		m_out.resize(PNG_BUFFER_SIZE);
		m_line.resize(1 + static_cast<size_t>(width) * 3);

		static constexpr u8 signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
		Write(signature, sizeof(signature));
		WriteHeader(1); // the height is set at the end

		u8 phys[9];
		PutBE32(phys, (dpi_x * 10000 + 127) / 254); // per metre
		PutBE32(phys + 4, (dpi_y * 10000 + 127) / 254);
		phys[8] = 1;
		Chunk("pHYs", phys, sizeof(phys));
		return true;
	}

	void PageWriter::Write(const void* data, size_t size)
	{
		if (std::fwrite(data, 1, size, m_file.get()) != size)
			m_error = true;
	}

	void PageWriter::Chunk(const char* type, const u8* data, u32 size)
	{
		u8 header[8];
		PutBE32(header, size);
		std::memcpy(header + 4, type, 4);

		u32 crc = static_cast<u32>(crc32(0, header + 4, 4));
		if (size > 0) // starts again without data
			crc = static_cast<u32>(crc32(crc, data, size));
		u8 trailer[4];
		PutBE32(trailer, crc);

		Write(header, sizeof(header));
		Write(data, size);
		Write(trailer, sizeof(trailer));
	}

	void PageWriter::WriteHeader(u32 height)
	{
		u8 header[13] = {};
		PutBE32(header, m_width);
		PutBE32(header + 4, height);
		header[8] = 8; // bits
		header[9] = 2; // RGB
		Chunk("IHDR", header, sizeof(header));
	}

	void PageWriter::Deflate(const u8* data, size_t size, int flush)
	{
		m_zlib.next_in = const_cast<Bytef*>(data);
		m_zlib.avail_in = static_cast<uInt>(size);
		do
		{
			m_zlib.next_out = m_out.data();
			m_zlib.avail_out = static_cast<uInt>(m_out.size());
			deflate(&m_zlib, flush);
			if (const size_t written = m_out.size() - m_zlib.avail_out; written > 0)
				Chunk("IDAT", m_out.data(), static_cast<u32>(written));
		} while (m_zlib.avail_out == 0);
	}

	void PageWriter::Row(const u8* rgb)
	{
		if (!m_file)
			return;

		m_line[0] = 0; // no filter
		std::memcpy(&m_line[1], rgb, m_line.size() - 1);
		Deflate(m_line.data(), m_line.size(), Z_NO_FLUSH);
		m_rows++;
	}

	void PageWriter::BlankRows(u32 count)
	{
		if (!m_file || count == 0)
			return;

		const std::vector<u8> white(static_cast<size_t>(m_width) * 3, 0xff);
		for (u32 i = 0; i < count; i++)
			Row(white.data());
	}

	void PageWriter::End()
	{
		deflateEnd(&m_zlib);
		m_file.reset();
	}

	void PageWriter::Close()
	{
		if (!m_file)
			return;

		if (m_rows == 0)
			BlankRows(1);

		Deflate(nullptr, 0, Z_FINISH);
		Chunk("IEND", nullptr, 0);
		if (FileSystem::FSeek64(m_file.get(), 8, SEEK_SET) == 0)
			WriteHeader(m_rows);
		else
			m_error = true;
		if (std::fflush(m_file.get()) != 0)
			m_error = true;
		End();

		if (m_error)
		{
			Host::AddIconOSDMessage("USBPrinter", ICON_FA_TRIANGLE_EXCLAMATION,
				fmt::format(TRANSLATE_FS("USB", "Failed to write the printed page to '{}'."), m_path), Host::OSD_ERROR_DURATION);
			return;
		}

		Console.WriteLn("Printer: Saved a page of %ux%u to '%s'", m_width, m_rows, m_path.c_str());
		Host::AddIconOSDMessage("USBPrinter", ICON_FA_PRINT,
			fmt::format(TRANSLATE_FS("USB", "Printed page saved to '{}'."), Path::GetFileName(m_path)), Host::OSD_INFO_DURATION);
	}

	void PageWriter::Cancel()
	{
		if (!m_file)
			return;

		End();
		Console.Warning("Printer: Removing the incomplete page '%s'", m_path.c_str());
		FileSystem::DeleteFilePath(m_path.c_str());
	}

	void InkPage::Begin(u32 width, u32 height, u32 dpi_x, u32 dpi_y, u32 png_dpi, float dot_gain)
	{
		m_scale_x = std::max((dpi_x + png_dpi / 2) / png_dpi, 1u);
		m_scale_y = std::max((dpi_y + png_dpi / 2) / png_dpi, 1u);
		m_width = std::max((width + m_scale_x - 1) / m_scale_x, 1u);
		m_height = (height + m_scale_y - 1) / m_scale_y;
		m_rows.clear();
		m_rgb.assign(static_cast<size_t>(m_width) * 3, 0xff);
		m_lost_rows = 0;
		for (size_t i = 0; i < m_light.size(); i++)
			m_light[i] = std::pow(1.0f - static_cast<float>(i) / (m_light.size() - 1), dot_gain);
		m_writer.Open(m_width, dpi_x / m_scale_x, dpi_y / m_scale_y);
	}

	void InkPage::Draw(s32 x, s32 y, const u8* data, u32 size, u32 bits, const Ink& ink, const u16 (&level_scale)[4])
	{
		if (!IsOpen() || y < 0 || std::all_of(data, data + size, [](u8 value) { return value == 0; }))
			return;

		const u32 row = static_cast<u32>(y) / m_scale_y;
		if (m_height != 0 && row >= m_height)
			return;
		if (row < m_writer.GetRows())
		{
			m_lost_rows++;
			return;
		}

		const u32 index = row - m_writer.GetRows();
		while (m_rows.size() <= index)
			m_rows.emplace_back(static_cast<size_t>(m_width) * 4, 0);

		u32 weights[4][4];
		for (u32 level = 0; level < 4; level++)
		{
			for (u32 i = 0; i < 4; i++)
				weights[level][i] = ink.cmyk[i] * level_scale[level] / 256;
		}

		std::vector<u32>& pixels = m_rows[index];
		const u32 mask = (1u << bits) - 1;
		for (u32 i = 0; i < size; i++)
		{
			if (data[i] == 0)
				continue;

			for (u32 shift = 8, dot = 0; shift > 0; dot++)
			{
				shift -= bits;
				const u32 level = (data[i] >> shift) & mask;
				const s64 dot_x = static_cast<s64>(x) + i * (8 / bits) + dot;
				if (level == 0 || dot_x < 0)
					continue;
				const u64 pixel = static_cast<u64>(dot_x) / m_scale_x;
				if (pixel >= m_width)
					return;
				for (u32 j = 0; j < 4; j++)
					pixels[pixel * 4 + j] += weights[level][j];
			}
		}
	}

	void InkPage::WriteRow()
	{
		if (m_rows.empty())
		{
			m_writer.BlankRows(1);
			return;
		}

		const std::vector<u32>& pixels = m_rows.front();
		const u32 full = 256 * m_scale_x * m_scale_y;
		const auto get_light = [this, full](u32 ink) { return m_light[std::min(ink, full) * (m_light.size() - 1) / full]; };
		for (u32 x = 0; x < m_width; x++)
		{
			const u32* cmyk = &pixels[static_cast<size_t>(x) * 4];
			const float black = get_light(cmyk[3]);
			for (u32 i = 0; i < 3; i++)
				m_rgb[static_cast<size_t>(x) * 3 + i] = static_cast<u8>(255.0f * get_light(cmyk[i]) * black + 0.5f);
		}
		m_rows.pop_front();
		m_writer.Row(m_rgb.data());
	}

	void InkPage::FinishRows(s32 y)
	{
		if (!IsOpen() || y <= 0)
			return;

		u32 end = static_cast<u32>(y) / m_scale_y;
		if (m_height != 0)
			end = std::min(end, m_height);
		while (m_writer.GetRows() < end)
			WriteRow();
	}

	void InkPage::End()
	{
		if (!IsOpen())
			return;

		while (!m_rows.empty())
			WriteRow();
		if (m_height > m_writer.GetRows())
			m_writer.BlankRows(m_height - m_writer.GetRows());
		if (m_lost_rows > 0)
			Console.Warning("Printer: %u rows were printed above the finished part of the page", m_lost_rows);
		m_writer.Close();
	}

	void InkPage::Cancel()
	{
		m_rows.clear();
		m_writer.Cancel();
	}
} // namespace usb_printer
