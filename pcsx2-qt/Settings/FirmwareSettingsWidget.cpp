// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "FirmwareSettingsWidget.h"
#include "EEPROMEditorDialog.h"
#include "QtHost.h"
#include "QtUtils.h"
#include "SettingsWindow.h"

#include "pcsx2/Config.h"
#include "pcsx2/Host.h"
#include "pcsx2/ps2/BiosTools.h"
#include "pcsx2/SIO/Memcard/PocketStation.h"

#include "common/FileSystem.h"
#include "common/Path.h"
#include "common/StringUtil.h"

#include <QtWidgets/QComboBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QFormLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QMessageBox>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QVBoxLayout>

#include <algorithm>
#include <array>
#include <iterator>

using namespace ConsoleModels;

static constexpr s64 MAX_BIOS_FILE_SIZE = 8 * 1024 * 1024;

// Entries of the type filter of the BIOS list: the kinds of console each one shows.
struct KindFilter
{
	const char* label;
	u32 kinds;
};
static constexpr KindFilter s_kind_filters[] = {
	{QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "All"), ~0u},
	{QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "Fat"), KindBit(Kind::Fat)},
	{QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "Slim"), KindBit(Kind::Slim)},
	{QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "PSX"), KindBit(Kind::PSX)},
	{QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "Other"), KindBit(Kind::TV) | KindBit(Kind::Arcade) | KindBit(Kind::Unknown)},
};

// Groups of the page.
enum Group
{
	GROUP_CONSOLE,
	GROUP_MECHACON,
	GROUP_DESR,
	GROUP_POCKETSTATION,
	GROUP_COUNT
};
static constexpr std::array<const char*, GROUP_COUNT> s_group_titles = {
	QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "Console"),
	QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "MechaCon"),
	QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "PSX (DESR)"),
	QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "PocketStation"),
};

// Files named like the BIOS. Setting ([Security] key): empty = automatic, BIOS_FILE_NONE, or a file.
struct FileRow
{
	Group group;
	const char* label;
	const char* key;
	const char* ext; // of the automatic file
	std::array<const char*, 3> list_exts; // files of the BIOS folder offered in the list
	s64 list_size; // ... and files of this size, 0 = none
	u32 required_flags; // ModelFlags of the BIOS for which the file is used
	bool allow_none;
	bool editable; // has an Edit button (EEPROM)
	bool created_at_boot; // a missing automatic file is created
	const char* file_filter;
	const char* help_title;
	const char* help;
};
static constexpr FileRow s_file_rows[] = {
	{GROUP_CONSOLE, QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "DVD ROM:"), "DvdRomFile", "rom1", {"rom1"}, 0, 0, true, false, false,
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "DVD ROM (*.rom1 *.bin);;All Files (*)"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "DVD ROM"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "ROM1, which holds the DVD player. Automatic uses the file named like the BIOS with the extension .rom1.")},
	{GROUP_MECHACON, QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "EEPROM:"), "NvRamFile", "nvm", {"nvm"}, 0, 0, false, true, true,
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "EEPROM (*.nvm *.bin);;All Files (*)"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "EEPROM"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "The EEPROM of the MechaCon (NVM file, 1 KB). Automatic uses the file named like the BIOS with the "
													"extension .nvm, it is created at the first boot. Edit changes the IDs, the model name and the region "
													"settings in it.")},
	{GROUP_DESR, QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "XFROM:"), "XFromFile", "xfrom", {"xfrom"}, 8650752, MODEL_DESR, true, false, false,
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "XFROM (*.xfrom *.bin);;All Files (*)"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "XFROM"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "The NAND flash of the PSX (DESR) with its OSD, with the spare area (8650752 bytes).")},
	{GROUP_DESR, QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "DVRP firmware:"), "DvrpFirmwareFile", "dvrp", {"dvrp", "udm", "star"}, 0, MODEL_DESR, true,
		false, false, QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "DVRP Firmware (*.dvrp *.udm *.star);;All Files (*)"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "DVRP Firmware"),
		QT_TRANSLATE_NOOP("FirmwareSettingsWidget", "The firmware of the PSX's DVR processor (.udm or .star file).")},
};

static bool RowUsed(const FileRow& row, u32 flags)
{
	return (flags & row.required_flags) == row.required_flags;
}

static bool RowListsFile(const FileRow& row, const std::string& name, s64 size)
{
	const std::string_view ext = Path::GetExtension(name);
	return (row.list_size != 0 && size == row.list_size) ||
	       std::any_of(row.list_exts.begin(), row.list_exts.end(), [ext](const char* e) { return e && StringUtil::compareNoCase(ext, e); });
}

FirmwareSettingsWidget::FirmwareSettingsWidget(SettingsWindow* settings_dialog, QWidget* parent)
	: SettingsWidget(settings_dialog, parent)
{
	QWidget* contents = new QWidget(this);
	QVBoxLayout* main_layout = new QVBoxLayout(contents);
	main_layout->setContentsMargins(0, 0, 0, 0);

	std::array<QFormLayout*, GROUP_COUNT> layouts;
	for (int i = 0; i < GROUP_COUNT; i++)
	{
		QGroupBox* box = new QGroupBox(tr(s_group_titles[i]), contents);
		layouts[i] = new QFormLayout(box);
		main_layout->addWidget(box);
	}
	main_layout->addStretch(1);

	// BIOS, with the type filter.
	QWidget* bios_row = new QWidget(contents);
	QHBoxLayout* bios_layout = new QHBoxLayout(bios_row);
	bios_layout->setContentsMargins(0, 0, 0, 0);
	m_bios = new QComboBox(bios_row);
	m_bios->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	m_bios->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_bios->setMinimumContentsLength(30);
	m_kind_filter = new QComboBox(bios_row);
	for (const KindFilter& f : s_kind_filters)
		m_kind_filter->addItem(tr(f.label));
	QPushButton* refresh_button = new QPushButton(tr("Refresh"), bios_row);
	bios_layout->addWidget(m_bios, 1);
	bios_layout->addWidget(m_kind_filter);
	bios_layout->addWidget(refresh_button);
	layouts[GROUP_CONSOLE]->addRow(tr("BIOS:"), bios_row);

	// Always three lines, so the rows below don't move when another BIOS is selected. Notes go to the tooltip.
	m_bios_info = new QLabel(contents);
	m_bios_info->setTextInteractionFlags(Qt::TextSelectableByMouse);
	m_bios_info->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	m_bios_info->setFixedHeight(m_bios_info->fontMetrics().lineSpacing() * 3);
	m_bios_info->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
	layouts[GROUP_CONSOLE]->addRow(QString(), m_bios_info);

	// MechaCon firmware and key store come before the table's rows of the group.
	m_mecha_fw = addFileRow(layouts[GROUP_MECHACON], tr("Firmware:"), "MechaconFirmwareFile", tr("MechaCon Firmware (*.bin);;All Files (*)"));
	m_mecha_info = new QLabel(contents);
	m_mecha_info->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
	layouts[GROUP_MECHACON]->addRow(QString(), m_mecha_info);

	QWidget* eks_row = new QWidget(contents);
	QHBoxLayout* eks_layout = new QHBoxLayout(eks_row);
	eks_layout->setContentsMargins(0, 0, 0, 0);
	m_eks = new QLineEdit(eks_row);
	QPushButton* eks_browse = new QPushButton(tr("Browse..."), eks_row);
	eks_layout->addWidget(m_eks, 1);
	eks_layout->addWidget(eks_browse);
	layouts[GROUP_MECHACON]->addRow(tr("Encrypted key store:"), eks_row);

	m_pocketstation_bios = addFileRow(layouts[GROUP_POCKETSTATION], tr("BIOS:"), "PocketStationBiosFile",
		tr("PocketStation BIOS (*.bin *.rom);;All Files (*)"));

	m_rows.resize(std::size(s_file_rows));
	for (int i = 0; i < GROUP_COUNT; i++)
		addTableRows(layouts[i], i);

	addTab(QString(), contents);

	dialog()->registerWidgetHelp(m_bios, tr("BIOS"), tr("None"),
		tr("The BIOS of the console, the same setting as on the BIOS page. The list to the right shows only one type of console. "
		   "Below it: the console the BIOS comes from and its MechaCon."));
	dialog()->registerWidgetHelp(m_mecha_fw, tr("MechaCon Firmware"), tr("None"),
		tr("A dump of the MechaCon firmware runs the S-commands instead of the high level emulation. Only the Dragon (5.xx and 6.xx) "
		   "can be emulated. Automatic picks the newest dump in the BIOS folder which belongs to the selected BIOS. The list shows those first, then "
		   "the dumps of other models, which can be selected too."));
	dialog()->registerWidgetHelp(m_pocketstation_bios, tr("PocketStation BIOS"), tr("Automatic"),
		tr("The BIOS of the PocketStation (16 KB). With it the PocketStation in a memory card slot is emulated: its screen is "
		   "shown on the OSD, it has its own buttons and can be taken out of the slot. Automatic uses the newest one in the "
		   "BIOS folder, J110 before J061. Without a BIOS the console only gets answers to its PocketStation commands."));
	dialog()->registerWidgetHelp(m_eks, tr("Encrypted Key Store"), tr("None"),
		tr("The encrypted key store of the MechaCon (eks.bin, 1 KB), needed by the firmware. The same setting as in the "
		   "MagicGate settings on the Advanced page."));

	connect(refresh_button, &QPushButton::clicked, this, &FirmwareSettingsWidget::refresh);
	connect(m_kind_filter, &QComboBox::currentIndexChanged, this, &FirmwareSettingsWidget::onKindFilterChanged);
	connect(m_bios, &QComboBox::currentIndexChanged, this, &FirmwareSettingsWidget::onBiosChanged);
	connect(m_eks, &QLineEdit::editingFinished, this, &FirmwareSettingsWidget::onEksEditingFinished);
	connect(eks_browse, &QPushButton::clicked, this, [this]() {
		const QString path = QDir::toNativeSeparators(QFileDialog::getOpenFileName(QtUtils::GetRootWidget(this),
			tr("Select Encrypted Key Store"), m_eks->text(), tr("Key Store (*.bin);;All Files (*)")));
		if (path.isEmpty())
			return;
		m_eks->setText(path);
		onEksEditingFinished();
	});

	refresh();
}

FirmwareSettingsWidget::~FirmwareSettingsWidget() = default;

void FirmwareSettingsWidget::addTableRows(QFormLayout* layout, int group)
{
	for (size_t i = 0; i < std::size(s_file_rows); i++)
	{
		const FileRow& row = s_file_rows[i];
		if (row.group != group)
			continue;
		QPushButton* edit = nullptr;
		m_rows[i] = addFileRow(layout, tr(row.label), row.key, tr(row.file_filter), row.editable ? &edit : nullptr, tr("Edit..."));
		if (edit)
			connect(edit, &QPushButton::clicked, this, &FirmwareSettingsWidget::onEditEEPROMClicked);
		dialog()->registerWidgetHelp(m_rows[i], tr(row.help_title), tr("Automatic"), tr(row.help));
	}
}

QComboBox* FirmwareSettingsWidget::addFileRow(QFormLayout* layout, const QString& label, const char* key, const QString& filter,
	QPushButton** extra_button, const QString& extra_label)
{
	QWidget* row = new QWidget(layout->parentWidget());
	QHBoxLayout* row_layout = new QHBoxLayout(row);
	row_layout->setContentsMargins(0, 0, 0, 0);
	QComboBox* combo = new QComboBox(row);
	combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	combo->setMinimumContentsLength(30);
	combo->setProperty("key", QString::fromLatin1(key));
	QPushButton* browse_button = new QPushButton(tr("Browse..."), row);
	row_layout->addWidget(combo, 1);
	row_layout->addWidget(browse_button);
	if (extra_button)
	{
		*extra_button = new QPushButton(extra_label, row);
		row_layout->addWidget(*extra_button);
	}
	layout->addRow(label, row);

	connect(combo, &QComboBox::currentIndexChanged, this, &FirmwareSettingsWidget::onFileComboChanged);
	connect(browse_button, &QPushButton::clicked, this, [this, combo, filter]() { browse(combo, filter); });
	return combo;
}

void FirmwareSettingsWidget::setSetting(const char* section, const char* key, const std::string& value)
{
	if (Host::GetBaseStringSettingValue(section, key) == value)
		return;
	Host::SetBaseStringSettingValue(section, key, value.c_str());
	Host::CommitBaseSettingChanges();
	g_emu_thread->applySettings();
}

void FirmwareSettingsWidget::browse(QComboBox* combo, const QString& filter)
{
	const QString path = QDir::toNativeSeparators(QFileDialog::getOpenFileName(
		QtUtils::GetRootWidget(this), tr("Select File"), QString::fromStdString(m_bios_dir), filter));
	if (path.isEmpty())
		return;

	// Files in the BIOS folder are stored by name, like the BIOS itself.
	std::string value = path.toStdString();
	if (Path::Canonicalize(Path::GetDirectory(value)) == Path::Canonicalize(m_bios_dir))
		value = std::string(Path::GetFileName(value));

	setSetting("Security", combo->property("key").toString().toUtf8().constData(), value);
	fillFileCombos();
	updateInfo();
}

void FirmwareSettingsWidget::refresh()
{
	m_bios_dir = EmuFolders::Bios;
	m_bios_files.clear();
	m_dir_files.clear();

	FileSystem::FindResultsArray files;
	FileSystem::FindFiles(m_bios_dir.c_str(), "*", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_HIDDEN_FILES, &files);
	for (const FILESYSTEM_FIND_DATA& fd : files)
	{
		std::string name(Path::GetFileName(fd.FileName));
		m_dir_files.push_back({name, fd.Size});

		// Big files (HDD images) are no BIOS, don't read them.
		if (fd.Size <= 0 || fd.Size > MAX_BIOS_FILE_SIZE)
			continue;
		BiosFile bios;
		std::string zone;
		if (!IsBIOS(fd.FileName.c_str(), bios.version, bios.description, bios.region, zone, &bios.romver))
			continue;
		bios.name = std::move(name);
		bios.model = FindModel(bios.romver);
		m_bios_files.push_back(std::move(bios));
	}
	std::sort(m_bios_files.begin(), m_bios_files.end(), [](const BiosFile& a, const BiosFile& b) { return a.name < b.name; });
	std::sort(m_dir_files.begin(), m_dir_files.end(), [](const DirFile& a, const DirFile& b) { return a.name < b.name; });
	m_mecha_files = FindMechaFirmwares(m_bios_dir);

	// Start with the first filter (after "All") which shows the selected BIOS, so the list isn't too long.
	{
		QSignalBlocker sb(m_kind_filter);
		const u32 kind = KindBit(GetKind(currentBios() ? currentBios()->model : nullptr));
		const auto it = std::find_if(std::begin(s_kind_filters) + 1, std::end(s_kind_filters), [kind](const KindFilter& f) { return f.kinds & kind; });
		m_kind_filter->setCurrentIndex(currentBios() && it != std::end(s_kind_filters) ? static_cast<int>(it - std::begin(s_kind_filters)) : 0);
	}

	m_eks->setText(QString::fromStdString(Host::GetBaseStringSettingValue("Security", "MgEncryptedKeyStoreFile")));
	fillBiosCombo();
	fillFileCombos();
	updateInfo();
}

void FirmwareSettingsWidget::fillBiosCombo()
{
	QSignalBlocker sb(m_bios);
	m_bios->clear();

	const std::string selected = Host::GetBaseStringSettingValue("Filenames", "BIOS");
	const u32 kinds = s_kind_filters[std::max(m_kind_filter->currentIndex(), 0)].kinds;
	bool found = false;
	for (const BiosFile& bios : m_bios_files)
	{
		if (!(kinds & KindBit(GetKind(bios.model))) && bios.name != selected)
			continue;
		const QString models = bios.model ? QString::fromUtf8(bios.model->models) : QString::fromStdString(bios.romver);
		m_bios->addItem(QStringLiteral("%1 — %2, %3 (%4)")
							.arg(QString::fromStdString(bios.name))
							.arg(tr(GetKindName(GetKind(bios.model))))
							.arg(models)
							.arg(QString::fromStdString(bios.description).simplified()),
			QString::fromStdString(bios.name));
		if (bios.name == selected)
		{
			m_bios->setCurrentIndex(m_bios->count() - 1);
			found = true;
		}
	}
	if (!found)
	{
		m_bios->insertItem(0, selected.empty() ? tr("(none selected)") : tr("%1 (not found)").arg(QString::fromStdString(selected)),
			QString::fromStdString(selected));
		m_bios->setCurrentIndex(0);
	}
}

const FirmwareSettingsWidget::BiosFile* FirmwareSettingsWidget::currentBios() const
{
	const std::string selected = Host::GetBaseStringSettingValue("Filenames", "BIOS");
	const auto it = std::find_if(m_bios_files.begin(), m_bios_files.end(), [&](const BiosFile& b) { return b.name == selected; });
	return (it != m_bios_files.end()) ? &*it : nullptr;
}

u32 FirmwareSettingsWidget::currentFlags() const
{
	const BiosFile* bios = currentBios();
	return GetFlags(bios ? bios->model : nullptr);
}

std::string FirmwareSettingsWidget::companionFile(const char* ext) const
{
	// Like OpenBiosCompanionFile: <bios>.<ext>, then the BIOS name with its extension replaced, in any case.
	const BiosFile* bios = currentBios();
	if (!bios)
		return {};
	for (const std::string& name : {bios->name + "." + ext, Path::ReplaceExtension(bios->name, ext)})
	{
		const auto it = std::find_if(m_dir_files.begin(), m_dir_files.end(), [&](const DirFile& f) { return StringUtil::compareNoCase(f.name, name); });
		if (it != m_dir_files.end())
			return it->name;
	}
	return {};
}

std::string FirmwareSettingsWidget::resolveFilePath(const char* key, const char* ext) const
{
	const std::string value = Host::GetBaseStringSettingValue("Security", key);
	if (!value.empty())
		return GetBiosFolderFilePath(value);
	const std::string companion = companionFile(ext);
	if (!companion.empty())
		return Path::Combine(m_bios_dir, companion);
	// Not there yet: where it will be created (cdvdGetNVRAMPath).
	return currentBios() ? Path::Combine(m_bios_dir, Path::ReplaceExtension(currentBios()->name, ext)) : std::string();
}

void FirmwareSettingsWidget::setComboValue(QComboBox* combo, const std::string& value, const QString& unlisted_suffix)
{
	const QString qvalue = QString::fromStdString(value);
	int index = combo->findData(qvalue);
	if (index < 0)
	{
		const bool exists = FileSystem::FileExists(GetBiosFolderFilePath(value).c_str());
		combo->addItem(qvalue + (exists ? unlisted_suffix : tr(" (not found)")), qvalue);
		index = combo->count() - 1;
	}
	combo->setCurrentIndex(index);
}

void FirmwareSettingsWidget::fillFileCombos()
{
	const u32 flags = currentFlags();

	for (size_t i = 0; i < std::size(s_file_rows); i++)
	{
		const FileRow& row = s_file_rows[i];
		QComboBox* combo = m_rows[i];
		QSignalBlocker sb(combo);
		combo->clear();

		const std::string companion = companionFile(row.ext);
		const QString ext = QString::fromLatin1(row.ext);
		QString automatic;
		if (!companion.empty())
			automatic = tr("Automatic (%1)").arg(QString::fromStdString(companion));
		else if (row.created_at_boot && currentBios())
			automatic = tr("Automatic (%1, created at the first boot)").arg(QString::fromStdString(Path::ReplaceExtension(currentBios()->name, row.ext)));
		else
			automatic = tr("Automatic (no .%1 file next to the BIOS)").arg(ext);
		combo->addItem(automatic, QString());
		if (row.allow_none)
			combo->addItem(tr("None"), QString::fromLatin1(BIOS_FILE_NONE));
		for (const DirFile& f : m_dir_files)
		{
			if (RowListsFile(row, f.name, f.size))
				combo->addItem(QString::fromStdString(f.name), QString::fromStdString(f.name));
		}
		setComboValue(combo, Host::GetBaseStringSettingValue("Security", row.key));

		combo->setEnabled(RowUsed(row, flags));
	}

	fillMechaCombo();
	fillPocketStationCombo();
}

void FirmwareSettingsWidget::fillPocketStationCombo()
{
	QSignalBlocker sb(m_pocketstation_bios);
	m_pocketstation_bios->clear();

	const std::string best = PocketStation::FindBios(m_bios_dir);
	m_pocketstation_bios->addItem(best.empty() ? tr("Automatic (none found, high level emulation)") :
	                                             tr("Automatic (%1)").arg(QtUtils::StringViewToQString(Path::GetFileName(best))),
		QString());
	m_pocketstation_bios->addItem(tr("None (high level emulation)"), QString::fromLatin1(BIOS_FILE_NONE));
	for (const DirFile& f : m_dir_files)
	{
		std::string version;
		if (f.size != PocketStation::BIOS_SIZE || !PocketStation::IsBiosFile(Path::Combine(m_bios_dir, f.name), &version))
			continue;
		m_pocketstation_bios->addItem(tr("%1 — %2").arg(QString::fromStdString(f.name)).arg(QString::fromStdString(version)),
			QString::fromStdString(f.name));
	}

	setComboValue(m_pocketstation_bios, Host::GetBaseStringSettingValue("Security", "PocketStationBiosFile"),
		tr(" (not in the BIOS folder)"));
}

void FirmwareSettingsWidget::fillMechaCombo()
{
	QSignalBlocker sb(m_mecha_fw);
	m_mecha_fw->clear();

	const BiosFile* bios = currentBios();
	const Model* model = bios ? bios->model : nullptr;

	// A dump belongs to the model when the table says so. Unknown dumps count when they are for the right CPU, they
	// could be a version not in the table. Without a model every dump fits. Automatic only uses fitting dumps, the
	// list offers all of them: fitting ones first, then the others.
	const auto fits = [model](const MechaFirmwareFile& f) {
		return !model || (f.info ? IsMechaFirmwareCompatible(*model, *f.info) : f.cpu == model->mecha_cpu);
	};

	// What automatic picks in MechaLLE.
	const MechaFirmwareFile* best = model ? PickAutoMechaFirmware(*model, m_mecha_files, bios->region) : nullptr;

	m_mecha_fw->addItem(tr("None (high level emulation)"), QString());
	m_mecha_fw->addItem(best ? tr("Automatic (%1)").arg(QtUtils::StringViewToQString(Path::GetFileName(best->path))) :
	                           tr("Automatic (none found, high level emulation)"),
		QString::fromLatin1(MECHA_FIRMWARE_AUTO));

	for (const bool fitting : {true, false})
	{
		bool first = true;
		for (const MechaFirmwareFile& f : m_mecha_files)
		{
			if (fits(f) != fitting)
				continue;
			if (first)
				m_mecha_fw->insertSeparator(m_mecha_fw->count());
			first = false;

			const QString name = QtUtils::StringViewToQString(Path::GetFileName(f.path));
			QString label = f.info ? tr("%1 — %2, %3").arg(name).arg(QString::fromUtf8(f.info->version)).arg(QString::fromUtf8(f.info->chip)) :
			                         tr("%1 — unknown %2 firmware").arg(name).arg(QString::fromUtf8(GetMechaCpuName(f.cpu)));
			if (!fitting)
				label += tr(" (other model)");
			if (!IsMechaCpuEmulated(f.cpu))
				label += tr(" (not emulated)");
			m_mecha_fw->addItem(label, name);
		}
	}

	setComboValue(m_mecha_fw, Host::GetBaseStringSettingValue("Security", "MechaconFirmwareFile"), tr(" (not in the BIOS folder)"));
}

void FirmwareSettingsWidget::updateInfo()
{
	const BiosFile* bios = currentBios();
	bool guessed = false;
	const Model* model = bios ? FindModel(bios->romver, &guessed) : nullptr;
	QString notes;
	if (!bios)
	{
		m_bios_info->setText(tr("No BIOS selected."));
	}
	else if (!model)
	{
		m_bios_info->setText(tr("ROMVER %1, the console is not in the table.").arg(QString::fromStdString(bios->romver)));
	}
	else
	{
		QString text = tr("<b>%1</b> %2, chassis %3<br>MechaCon %4 (%5), firmware %6<br>ROMVER %7")
						   .arg(tr(GetKindName(model->kind)))
						   .arg(QString::fromUtf8(model->models))
						   .arg(QString::fromUtf8(model->chassis))
						   .arg(QString::fromUtf8(model->mecha_chip))
						   .arg(QString::fromUtf8(GetMechaCpuName(model->mecha_cpu)))
						   .arg(QString::fromUtf8(model->mecha_firmware).replace(' ', QStringLiteral(", ")))
						   .arg(QString::fromStdString(bios->romver));
		if (guessed)
			notes = tr("Not in the table, guessed from another BIOS of the same version.");
		if (model->notes)
			notes += (notes.isEmpty() ? QString() : QStringLiteral("\n")) + QString::fromUtf8(model->notes);
		if (guessed || model->notes)
			text += QStringLiteral(" *");
		m_bios_info->setText(text);
	}
	m_bios_info->setToolTip(notes);

	// What the MechaCon setting will do: the CPU of the selected dump, else the one of the model.
	const std::string fw = Host::GetBaseStringSettingValue("Security", "MechaconFirmwareFile");
	const bool have_eks = !Host::GetBaseStringSettingValue("Security", "MgEncryptedKeyStoreFile").empty();
	const auto selected = std::find_if(m_mecha_files.begin(), m_mecha_files.end(),
		[&fw](const MechaFirmwareFile& f) { return Path::GetFileName(f.path) == fw || f.path == fw; });
	const MechaCpu cpu = (selected != m_mecha_files.end()) ? selected->cpu : model ? model->mecha_cpu : MechaCpu::Dragon;

	QString mecha;
	if (fw.empty())
		mecha = tr("The S-commands are emulated at a high level.");
	else if (!IsMechaCpuEmulated(cpu))
		mecha = tr("The SPC970 MechaCon is not emulated, the high level emulation is used.");
	else if (!have_eks && cpu == MechaCpu::Dragon)
		mecha = tr("The firmware needs the encrypted key store, without it the high level emulation is used.");
	else
		mecha = tr("Takes effect at the next boot.");
	m_mecha_info->setText(mecha);
}

void FirmwareSettingsWidget::onKindFilterChanged()
{
	fillBiosCombo();
}

void FirmwareSettingsWidget::onBiosChanged()
{
	const QString name = m_bios->currentData().toString();
	if (name.isEmpty())
		return;
	setSetting("Filenames", "BIOS", name.toStdString());
	fillFileCombos();
	updateInfo();
}

void FirmwareSettingsWidget::onFileComboChanged()
{
	QComboBox* combo = qobject_cast<QComboBox*>(sender());
	if (!combo)
		return;
	setSetting("Security", combo->property("key").toString().toUtf8().constData(), combo->currentData().toString().toStdString());
	updateInfo();
}

void FirmwareSettingsWidget::onEksEditingFinished()
{
	setSetting("Security", "MgEncryptedKeyStoreFile", m_eks->text().trimmed().toStdString());
	updateInfo();
}

void FirmwareSettingsWidget::onEditEEPROMClicked()
{
	if (QtHost::IsVMValid())
	{
		QMessageBox::information(QtUtils::GetRootWidget(this), tr("Edit EEPROM"),
			tr("Shut down the virtual machine first. It keeps its own copy of the EEPROM and would write it back."));
		return;
	}

	const auto row = std::find_if(std::begin(s_file_rows), std::end(s_file_rows), [](const FileRow& r) { return r.editable; });
	const std::string path = resolveFilePath(row->key, row->ext);
	if (path.empty() || !FileSystem::FileExists(path.c_str()))
	{
		QMessageBox::information(QtUtils::GetRootWidget(this), tr("Edit EEPROM"),
			tr("The EEPROM file doesn't exist yet. It is created when the BIOS boots for the first time."));
		return;
	}

	const BiosFile* bios = currentBios();
	const Model* model = bios ? bios->model : nullptr;
	EEPROMEditorDialog dlg(QtUtils::GetRootWidget(this), path, GetEepromLayout(model, bios ? bios->version : 0), GetFlags(model),
		Host::GetBaseStringSettingValue("Security", "MgEncryptedKeyStoreFile"), bios ? bios->version : 0, bios ? bios->romver : std::string(),
		bios ? ReadBiosRomFile(Path::Combine(m_bios_dir, bios->name).c_str(), "OSDVER") : std::string());
	if (dlg.isLoaded())
		dlg.exec();
}

#include "moc_FirmwareSettingsWidget.cpp"
