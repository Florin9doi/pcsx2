// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "EEPROMEditorDialog.h"

#include "pcsx2/CDVD/Mecha/MechaLLE.h"

#include "common/FileSystem.h"

#include <QtCore/QDir>
#include <QtWidgets/QCheckBox>
#include <QtWidgets/QDialogButtonBox>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <cstring>

using namespace ConsoleModels;

static constexpr size_t EEPROM_SIZE = 0x400;

namespace
{
	enum class FieldType : u8
	{
		Text, // ASCII, zero padded
		Hex,
	};

	enum class Checksum : u8
	{
		None,
		Inverted, // [offset + size] = 0, next byte = 0xFF - sum (Dragon IDs and model name)
		Plain, // [offset + size] = 0, next byte = sum (SPC970 model name)
		EvenOdd, // the two bytes after the field: sums of the even and of the odd bytes (MAC address)
	};

	enum class Content : u8
	{
		Fields,
		RegionCode, // checkboxes, encrypted with the key store
	};

	// Groups of the dialog, shown when the layout and the model flags fit.
	struct GroupDesc
	{
		const char* title;
		EepromLayout layout;
		u32 required_flags;
		Content content;
	};
	enum GroupId
	{
		GROUP_CONSOLE_DRAGON,
		GROUP_CONSOLE_SPC970,
		GROUP_REGION_PARAMS,
		GROUP_REGION_CODE,
	};
	constexpr GroupDesc s_groups[] = {
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console"), EepromLayout::Dragon, 0, Content::Fields},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console"), EepromLayout::SPC970, 0, Content::Fields},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Region Parameters"), EepromLayout::Dragon, MODEL_REGION_PARAMS, Content::Fields},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Region Code"), EepromLayout::Dragon, 0, Content::RegionCode},
	};

} // namespace

struct EEPROMEditorDialog::FieldDesc
{
	GroupId group;
	u32 required_flags;
	const char* label;
	u32 offset;
	u32 size;
	FieldType type;
	Checksum checksum;
	const char* tooltip;
};

namespace
{
	// Offsets from psdevwiki's MechaCon EEPROM layouts, checksums checked against dumps of real consoles.
	constexpr EEPROMEditorDialog::FieldDesc s_field_table[] = {
		{GROUP_CONSOLE_DRAGON, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model name:"), 0x1B0, 16, FieldType::Text, Checksum::Inverted,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model number, e.g. SCPH-70004. The OSD blocks the DVD player when it starts with DTL-H.")},
		{GROUP_CONSOLE_DRAGON, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "i.LINK ID:"), 0x1E0, 8, FieldType::Hex, Checksum::Inverted,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "EMCS ID (plant), model ID (3 bytes), i.LINK number (3 bytes), 0x80 (0xB0 on a PSX).")},
		{GROUP_CONSOLE_DRAGON, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console ID:"), 0x1F0, 8, FieldType::Hex, Checksum::Inverted,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console model ID (2 bytes), 01 11, serial number (3 bytes), EMCS ID.")},
		{GROUP_CONSOLE_SPC970, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model name:"), 0x1A0, 16, FieldType::Text, Checksum::Plain,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Model number, e.g. SCPH-39004. Not present with MechaCon 1.02 and 1.03.")},
		{GROUP_CONSOLE_SPC970, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "i.LINK ID:"), 0x1C0, 8, FieldType::Hex, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "07 (Sony), model ID (3 bytes), category and i.LINK number (4 bytes).")},
		{GROUP_CONSOLE_SPC970, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console ID:"), 0x1C8, 8, FieldType::Hex, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Console model ID (2 bytes), 01 11, serial number (3 bytes), EMCS ID.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "PS2 region:"), 0x180, 1, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "J, A, E, H or C. Patches ROMVER on the SCPH-79000 and later.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "OSD region and language:"), 0x181, 4, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Jjpn, Aeng, Eeng, Heng, Reng, Csch, Kkor, Htch or Aspa.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "PS1 region:"), 0x185, 1, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "J, A or E.")},
		{GROUP_REGION_PARAMS, 0, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "DVD player region:"), 0x186, 1, FieldType::Text, Checksum::None,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "J (2 NTSC), U (1), E (2 PAL), A (3), O (4 PAL), R (5), C (6) or M (4 NTSC).")},
		{GROUP_REGION_PARAMS, MODEL_MAC, QT_TRANSLATE_NOOP("EEPROMEditorDialog", "MAC address:"), 0x198, 6, FieldType::Hex, Checksum::EvenOdd,
			QT_TRANSLATE_NOOP("EEPROMEditorDialog", "6 bytes, hexadecimal.")},
	};

	// Bits of the region code.
	constexpr std::pair<const char*, u32> s_region_bits[] = {
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Japan"), 0}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "USA"), 1},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Europe"), 2}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Oceania"), 3},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Asia"), 4}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Russia"), 5},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "China"), 6}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Mexico"), 7},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Development"), 16},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Retail keys on development"), 17},
		{QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Arcade"), 18}, {QT_TRANSLATE_NOOP("EEPROMEditorDialog", "Prototype"), 19},
	};
} // namespace

static bool FlagsMatch(u32 flags, u32 required)
{
	return (flags & required) == required;
}

EEPROMEditorDialog::EEPROMEditorDialog(QWidget* parent, std::string path, EepromLayout layout, u32 model_flags,
	const std::string& eks_path)
	: QDialog(parent)
	, m_path(std::move(path))
{
	setWindowTitle(tr("Edit EEPROM"));

	std::optional<std::vector<u8>> data = FileSystem::ReadBinaryFile(m_path.c_str());
	if (!data.has_value() || data->size() != EEPROM_SIZE)
	{
		QMessageBox::critical(parent, tr("Edit EEPROM"),
			tr("%1 is not an EEPROM (1024 bytes).").arg(QDir::toNativeSeparators(QString::fromStdString(m_path))));
		return;
	}
	m_data = std::move(*data);
	m_loaded = true;
	// Like nvmlayouts in CDVD_internal.h: config1 of the BIOS 1.70+ layout (Dragon) or of the older one (SPC970).
	m_osd_config_offset = (layout == EepromLayout::Dragon) ? 0x2B0 : 0x300;

	QVBoxLayout* main_layout = new QVBoxLayout(this);
	QLabel* header = new QLabel(this);
	header->setWordWrap(true);
	header->setTextInteractionFlags(Qt::TextSelectableByMouse);
	header->setText(tr("%1<br>Layout: %2 MechaCon")
						.arg(QDir::toNativeSeparators(QString::fromStdString(m_path)).toHtmlEscaped())
						.arg(QString::fromUtf8(GetMechaCpuName(layout == EepromLayout::Dragon ? MechaCpu::Dragon : MechaCpu::SPC970))));
	main_layout->addWidget(header);

	for (size_t g = 0; g < std::size(s_groups); g++)
	{
		const GroupDesc& group = s_groups[g];
		if (group.layout != layout || !FlagsMatch(model_flags, group.required_flags))
			continue;

		QGroupBox* box = new QGroupBox(tr(group.title), this);
		main_layout->addWidget(box);

		if (group.content == Content::Fields)
		{
			QFormLayout* form = new QFormLayout(box);
			for (const auto& entry : s_field_table)
			{
				if (entry.group != static_cast<GroupId>(g) || !FlagsMatch(model_flags, entry.required_flags))
					continue;
				const FieldDesc* desc = &entry;
				Field f{desc, new QLineEdit(box), readField(*desc)};
				f.edit->setText(f.original);
				f.edit->setMaxLength(static_cast<int>(desc->type == FieldType::Text ? desc->size : desc->size * 3));
				f.edit->setToolTip(tr(desc->tooltip));
				form->addRow(tr(desc->label), f.edit);
				m_fields.push_back(f);
			}
			continue;
		}

		// Region code.
		QVBoxLayout* code_layout = new QVBoxLayout(box);
		std::optional<std::vector<u8>> eks;
		if (!eks_path.empty())
			eks = FileSystem::ReadBinaryFile(eks_path.c_str());
		m_have_eks = eks.has_value() && eks->size() == sizeof(m_eks);
		QLabel* label = new QLabel(box);
		label->setWordWrap(true);
		code_layout->addWidget(label);
		if (!m_have_eks)
		{
			label->setText(tr("The region code is encrypted, set the encrypted key store to edit it."));
			continue;
		}
		std::memcpy(m_eks.data(), eks->data(), sizeof(m_eks));
		m_have_region_code = MechaLLE::ReadRegionCode(m_data.data(), m_eks.data(), &m_region_flags);
		label->setText(m_have_region_code ? QString() :
		                                    tr("The EEPROM has no region code. The MechaCon firmware writes one from the BIOS region "
		                                       "at the next boot, or select the regions here."));
		label->setVisible(!m_have_region_code);

		QGridLayout* grid = new QGridLayout();
		int i = 0;
		for (const auto& [name, bit] : s_region_bits)
		{
			QCheckBox* check = new QCheckBox(tr(name), box);
			check->setChecked(m_have_region_code && (m_region_flags & (1u << bit)));
			grid->addWidget(check, i / 4, i % 4);
			m_region_boxes.emplace_back(check, 1u << bit);
			i++;
		}
		code_layout->addLayout(grid);
	}

	QLabel* note = new QLabel(tr("Checksums of the changed fields are updated. Keep a copy of the file, a wrong ID can make "
								 "MagicGate and DNAS fail."),
		this);
	note->setWordWrap(true);
	main_layout->addWidget(note);

	QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel, this);
	connect(buttons->button(QDialogButtonBox::Apply), &QPushButton::clicked, this, &EEPROMEditorDialog::onApply);
	m_reset_button = buttons->addButton(tr("Reset Settings..."), QDialogButtonBox::ResetRole);
	m_reset_button->setToolTip(tr("Clears the system settings of the browser (language, time zone, screen), so the BIOS shows its "
								  "initial setup at the next start. The IDs, the model name and the region stay."));
	connect(m_reset_button, &QPushButton::clicked, this, &EEPROMEditorDialog::onResetSettings);
	connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
	main_layout->addWidget(buttons);

	setMinimumWidth(480);
}

EEPROMEditorDialog::~EEPROMEditorDialog() = default;

QString EEPROMEditorDialog::readField(const FieldDesc& f) const
{
	const u8* p = &m_data[f.offset];
	if (f.type == FieldType::Hex)
	{
		QStringList bytes;
		for (u32 i = 0; i < f.size; i++)
			bytes.append(QStringLiteral("%1").arg(p[i], 2, 16, QLatin1Char('0')).toUpper());
		return bytes.join(QLatin1Char(' '));
	}

	// Text: up to the first byte which isn't printable (zero padding, or 0xFF on fats without the field).
	QString text;
	for (u32 i = 0; i < f.size && p[i] >= 0x20 && p[i] < 0x7F; i++)
		text.append(QLatin1Char(static_cast<char>(p[i])));
	return text;
}

bool EEPROMEditorDialog::parseField(const Field& f, std::vector<u8>* out, QString* error) const
{
	const FieldDesc& d = *f.desc;
	out->assign(d.size, 0);
	const QString text = f.edit->text();
	if (d.type == FieldType::Text)
	{
		const QByteArray bytes = text.toLatin1();
		if (std::any_of(bytes.begin(), bytes.end(), [](char c) { return static_cast<u8>(c) < 0x20 || static_cast<u8>(c) >= 0x7F; }))
		{
			*error = tr("Only ASCII characters are allowed.");
			return false;
		}
		std::memcpy(out->data(), bytes.constData(), std::min<size_t>(bytes.size(), d.size));
		return true;
	}

	QString digits = text;
	digits.remove(QLatin1Char(' ')).remove(QLatin1Char(':')).remove(QLatin1Char('-'));
	if (digits.size() != static_cast<qsizetype>(d.size * 2))
	{
		*error = tr("%1 hexadecimal digits are needed.").arg(d.size * 2);
		return false;
	}
	for (u32 i = 0; i < d.size; i++)
	{
		bool ok;
		(*out)[i] = static_cast<u8>(digits.mid(i * 2, 2).toUInt(&ok, 16));
		if (!ok)
		{
			*error = tr("%1 is not hexadecimal.").arg(digits.mid(i * 2, 2));
			return false;
		}
	}
	return true;
}

void EEPROMEditorDialog::updateChecksum(const FieldDesc& f)
{
	u8* p = &m_data[f.offset];
	u8 sums[2] = {}; // all bytes / even and odd bytes
	for (u32 i = 0; i < f.size; i++)
	{
		sums[0] += p[i];
		sums[1] += (i & 1) ? 0 : p[i];
	}
	switch (f.checksum)
	{
		case Checksum::Inverted:
			p[f.size] = 0;
			p[f.size + 1] = static_cast<u8>(0xFF - sums[0]);
			break;
		case Checksum::Plain:
			p[f.size] = 0;
			p[f.size + 1] = sums[0];
			break;
		case Checksum::EvenOdd:
			p[f.size] = sums[1];
			p[f.size + 1] = static_cast<u8>(sums[0] - sums[1]);
			break;
		default:
			break;
	}
}

void EEPROMEditorDialog::onResetSettings()
{
	if (QMessageBox::question(this, windowTitle(),
			tr("Reset the system settings when you click Apply?\n\nThe language, time zone, date format and screen "
			   "settings are cleared and the BIOS starts with its initial setup. The IDs, the model name and the region "
			   "stay. Shut the emulated console down first, it would write its settings back.")) != QMessageBox::Yes)
	{
		return;
	}
	m_reset_settings = true;
	m_reset_button->setEnabled(false);
	m_reset_button->setText(tr("Reset on Apply"));
}

void EEPROMEditorDialog::onApply()
{
	bool changed = false;

	if (m_reset_settings)
	{
		// Both blocks of config 1. Block 1 byte 2 bit 7 is the "initialized" flag of the OSD, zeros are a valid
		// block (the last byte is the sum of the others). Tested with BIOS 1.60 on MechaCon 3.06.
		std::fill_n(m_data.begin() + m_osd_config_offset, 32, 0);
		changed = true;
	}
	for (const Field& f : m_fields)
	{
		if (f.edit->text() == f.original)
			continue;
		std::vector<u8> value;
		QString error;
		if (!parseField(f, &value, &error))
		{
			f.edit->setFocus();
			QMessageBox::warning(this, windowTitle(), error);
			return;
		}
		std::memcpy(&m_data[f.desc->offset], value.data(), f.desc->size);
		updateChecksum(*f.desc);
		changed = true;
	}

	if (m_have_eks && !m_region_boxes.empty())
	{
		u32 flags = m_have_region_code ? m_region_flags : 0;
		for (const auto& [box, bit] : m_region_boxes)
			flags = box->isChecked() ? (flags | bit) : (flags & ~bit);
		// Without a code, only write one when a region was selected.
		if (flags != (m_have_region_code ? m_region_flags : 0))
		{
			MechaLLE::WriteRegionCode(m_data.data(), m_eks.data(), flags);
			changed = true;
		}
	}

	if (changed && !FileSystem::WriteBinaryFile(m_path.c_str(), m_data.data(), m_data.size()))
	{
		QMessageBox::critical(this, windowTitle(), tr("Can't write %1.").arg(QDir::toNativeSeparators(QString::fromStdString(m_path))));
		return;
	}
	accept();
}

#include "moc_EEPROMEditorDialog.cpp"
