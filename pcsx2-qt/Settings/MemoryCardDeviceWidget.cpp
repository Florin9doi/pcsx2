// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Settings/MemoryCardDeviceWidget.h"
#include "Settings/ControllerSettingsWindow.h"
#include "Settings/MemoryCardCreateDialog.h"
#include "Settings/InputBindingWidget.h"

#include "QtHost.h"
#include "QtUtils.h"

#include "pcsx2/Host.h"
#include "pcsx2/SIO/Memcard/MemoryCardFile.h"
#include "pcsx2/SIO/Memcard/PocketStation.h"

#include "common/StringUtil.h"

#include <QtCore/QDir>
#include <QtCore/QSignalBlocker>
#include <QtCore/QTimer>
#include <QtWidgets/QApplication>
#include <QtWidgets/QComboBox>
#include <QtWidgets/QFileDialog>
#include <QtWidgets/QGridLayout>
#include <QtWidgets/QGroupBox>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QLabel>
#include <QtWidgets/QLineEdit>
#include <QtWidgets/QListWidget>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QStackedWidget>
#include <QtWidgets/QVBoxLayout>

using McdSlots::Device;

static constexpr const char* CONFIG_SECTION = "MemoryCards";
static constexpr const char* s_mtap_slot_letters[] = {"A", "B", "C", "D"};

enum Page : int
{
	PAGE_NONE,
	PAGE_CARD,
	PAGE_MULTITAP,
	PAGE_CARTRIDGE,
};

static bool IsGameStudio(Device device)
{
	return (McdSlots::GetDeviceInfo(device).flags & McdSlots::DEV_GAMESTUDIO) != 0;
}

static std::string GetString(const std::string& key, const char* default_value = "")
{
	return Host::GetBaseStringSettingValue(CONFIG_SECTION, key.c_str(), default_value);
}

// Keys of the card in a slot: slot A of a multitap is the card of the console slot.
static std::string CardKey(u32 port, s32 mtap_slot, const char* name)
{
	if (mtap_slot <= 0)
		return StringUtil::StdStringFromFormat("Slot%u_%s", port + 1, name);
	return StringUtil::StdStringFromFormat("Multitap%u_Slot%d_%s", port + 1, mtap_slot + 1, name);
}

static uint CombinedSlot(u32 port, s32 mtap_slot)
{
	return FileMcd_ConvertToSlot(port, (mtap_slot < 0) ? 0 : static_cast<uint>(mtap_slot));
}

static std::string GetCardFilename(u32 port, s32 mtap_slot)
{
	return GetString(CardKey(port, mtap_slot, "Filename"), FileMcd_GetDefaultName(CombinedSlot(port, mtap_slot)).c_str());
}

static bool GetCardEnabled(u32 port, s32 mtap_slot)
{
	const uint slot = CombinedSlot(port, mtap_slot);
	return Host::GetBaseBoolSettingValue(CONFIG_SECTION, CardKey(port, mtap_slot, "Enable").c_str(), !FileMcd_IsMultitapSlot(slot));
}

MemoryCardDeviceWidget::MemoryCardDeviceWidget(QWidget* parent, ControllerSettingsWindow* dialog, u32 port, s32 mtap_slot)
	: QWidget(parent)
	, m_dialog(dialog)
	, m_port(port)
	, m_mtap_slot(mtap_slot)
{
	QVBoxLayout* layout = new QVBoxLayout(this);

	QHBoxLayout* header = new QHBoxLayout();
	QLabel* title = new QLabel(getTitle(), this);
	QFont title_font(title->font());
	title_font.setBold(true);
	title->setFont(title_font);
	header->addWidget(title);
	m_device_combo = new QComboBox(this);
	m_device_combo->setMinimumWidth(300);
	header->addWidget(m_device_combo);
	header->addStretch(1);
	layout->addLayout(header);

	m_pages = new QStackedWidget(this);
	layout->addWidget(m_pages, 1);

	// nothing connected
	m_none_label = new QLabel(tr("Nothing is connected to this slot."), m_pages);
	m_none_label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	m_pages->addWidget(m_none_label);

	// memory card
	{
		QWidget* page = new QWidget(m_pages);
		QVBoxLayout* page_layout = new QVBoxLayout(page);
		page_layout->setContentsMargins(0, 0, 0, 0);
		page_layout->addWidget(new QLabel(tr("Memory card file (from the memory card folder):"), page));
		m_card_list = new QListWidget(page);
		page_layout->addWidget(m_card_list, 1);
		m_card_warning = new QLabel(page);
		m_card_warning->setWordWrap(true);
		page_layout->addWidget(m_card_warning);
		QHBoxLayout* buttons = new QHBoxLayout();
		m_create_button = new QPushButton(tr("Create..."), page);
		QPushButton* refresh = new QPushButton(tr("Refresh"), page);
		buttons->addWidget(m_create_button);
		buttons->addWidget(refresh);
		buttons->addStretch(1);
		page_layout->addLayout(buttons);
		m_pocketstation_bindings = createPocketStationBindings(page);
		page_layout->addWidget(m_pocketstation_bindings);
		connect(m_card_list, &QListWidget::itemSelectionChanged, this, &MemoryCardDeviceWidget::onCardSelected);
		connect(m_create_button, &QPushButton::clicked, this, &MemoryCardDeviceWidget::onCreateClicked);
		connect(refresh, &QPushButton::clicked, this, &MemoryCardDeviceWidget::refreshCards);
		m_pages->addWidget(page);
	}

	// multitap
	m_multitap_label = new QLabel(m_pages);
	m_multitap_label->setWordWrap(true);
	m_multitap_label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
	m_pages->addWidget(m_multitap_label);

	// Game Studio cartridge
	{
		QWidget* page = new QWidget(m_pages);
		QVBoxLayout* page_layout = new QVBoxLayout(page);
		page_layout->setContentsMargins(0, 0, 0, 0);
		m_cartridge_label = new QLabel(page);
		m_cartridge_label->setWordWrap(true);
		page_layout->addWidget(m_cartridge_label);
		QHBoxLayout* file_row = new QHBoxLayout();
		m_cartridge_file = new QLineEdit(page);
		QPushButton* browse = new QPushButton(tr("Browse..."), page);
		file_row->addWidget(m_cartridge_file, 1);
		file_row->addWidget(browse);
		page_layout->addLayout(file_row);
		page_layout->addStretch(1);
		connect(browse, &QPushButton::clicked, this, &MemoryCardDeviceWidget::onBrowseCartridgeClicked);
		connect(m_cartridge_file, &QLineEdit::editingFinished, this, &MemoryCardDeviceWidget::onCartridgeEdited);
		m_pages->addWidget(page);
	}

	m_device = ReadDevice(m_port, m_mtap_slot);
	populateDevices();
	connect(m_device_combo, &QComboBox::currentIndexChanged, this, &MemoryCardDeviceWidget::onDeviceChanged);
	updatePage();
}

MemoryCardDeviceWidget::~MemoryCardDeviceWidget() = default;

void MemoryCardDeviceWidget::showEvent(QShowEvent* event)
{
	// The other slot or the Memory Cards settings may have changed meanwhile (one Game Studio cartridge, files).
	QWidget::showEvent(event);
	m_device = ReadDevice(m_port, m_mtap_slot);
	populateDevices();
	updatePage();
}

Device MemoryCardDeviceWidget::ReadMultitap(u32 port)
{
	const std::string value = GetString(StringUtil::StdStringFromFormat("Slot%u_Multitap", port + 1));
	if (value.empty())
	{
		// Before the setting existed the memory cards used the multitap of the pads.
		return Host::GetBaseBoolSettingValue("Pad", (port == 0) ? "MultitapPort1" : "MultitapPort2", false) ? Device::MultitapPS2 :
																												 Device::None;
	}

	const Device device = McdSlots::ParseDevice(value, Device::None);
	return (McdSlots::GetDeviceInfo(device).flags & McdSlots::DEV_MULTITAP) ? device : Device::None;
}

Device MemoryCardDeviceWidget::ReadDevice(u32 port, s32 mtap_slot)
{
	if (mtap_slot < 0)
	{
		const Device multitap = ReadMultitap(port);
		if (multitap != Device::None)
			return multitap;
	}

	Device device = McdSlots::ParseDevice(GetString(CardKey(port, mtap_slot, "Device")), Device::None);
	if (McdSlots::GetDeviceInfo(device).flags & McdSlots::DEV_MULTITAP)
		device = Device::None;
	if (IsGameStudio(device))
		return (mtap_slot < 0) ? device : Device::None;

	if (!GetCardEnabled(port, mtap_slot))
		return Device::None;

	if (device == Device::None)
	{
		// Not set yet: the file says what it is.
		const std::optional<AvailableMcdInfo> info = FileMcd_GetCardInfo(GetCardFilename(port, mtap_slot));
		device = (info.has_value() && info->file_type == MemoryCardFileType::PS1) ? Device::PS1Card : Device::PS2Card;
	}

	return device;
}

QString MemoryCardDeviceWidget::getTitle() const
{
	if (m_mtap_slot < 0)
		return tr("Memory Card Slot %1").arg(m_port + 1);
	return tr("Memory Card Slot %1-%2").arg(m_port + 1).arg(QString::fromLatin1(s_mtap_slot_letters[m_mtap_slot & 3]));
}

QString MemoryCardDeviceWidget::getDeviceName() const
{
	return qApp->translate("MemoryCardSlots", McdSlots::GetDeviceInfo(m_device).display_name);
}

QIcon MemoryCardDeviceWidget::getIcon() const
{
	return QIcon::fromTheme(QString::fromUtf8(McdSlots::GetDeviceInfo(m_device).icon_name));
}

u32 MemoryCardDeviceWidget::getAccepts() const
{
	if (m_mtap_slot < 0)
		return McdSlots::CONSOLE_SLOT_ACCEPTS;
	return McdSlots::GetDeviceInfo(ReadMultitap(m_port)).child_accepts;
}

std::string MemoryCardDeviceWidget::cardKey(const char* name) const
{
	return CardKey(m_port, m_mtap_slot, name);
}

std::string MemoryCardDeviceWidget::deviceKey() const
{
	return cardKey("Device");
}

void MemoryCardDeviceWidget::populateDevices()
{
	QSignalBlocker sb(m_device_combo);
	m_device_combo->clear();

	const u32 accepts = getAccepts();
	const Device other = (m_mtap_slot < 0) ? ReadDevice(m_port ^ 1, -1) : Device::None;
	for (const McdSlots::DeviceInfo& info : McdSlots::GetDevices())
	{
		if (!McdSlots::IsAllowed(info, accepts))
			continue;

		// There is only one Game Studio cartridge, it can't be in both slots.
		if ((info.flags & McdSlots::DEV_SINGLE) && info.device != m_device &&
			(McdSlots::GetDeviceInfo(other).flags & McdSlots::DEV_SINGLE))
		{
			continue;
		}

		m_device_combo->addItem(QIcon::fromTheme(QString::fromUtf8(info.icon_name)),
			qApp->translate("MemoryCardSlots", info.display_name), static_cast<int>(info.device));
	}

	const int index = m_device_combo->findData(static_cast<int>(m_device));
	m_device_combo->setCurrentIndex(std::max(index, 0));
}

void MemoryCardDeviceWidget::onDeviceChanged(int index)
{
	const Device device = static_cast<Device>(m_device_combo->itemData(index).toInt());
	const McdSlots::DeviceInfo& info = McdSlots::GetDeviceInfo(device);
	const bool had_multitap = (m_mtap_slot < 0 && ReadMultitap(m_port) != Device::None);
	const bool had_cartridge = IsGameStudio(McdSlots::ParseDevice(GetString(deviceKey()), Device::None));

	const auto set_string = [](const std::string& key, const char* value) {
		Host::SetBaseStringSettingValue(CONFIG_SECTION, key.c_str(), value);
	};
	const auto set_bool = [](const std::string& key, bool value) {
		Host::SetBaseBoolSettingValue(CONFIG_SECTION, key.c_str(), value);
	};

	if (m_mtap_slot < 0)
	{
		const std::string multitap_key = StringUtil::StdStringFromFormat("Slot%u_Multitap", m_port + 1);
		set_string(multitap_key, (info.flags & McdSlots::DEV_MULTITAP) ? info.config_name : "None");

		// Leaving the cartridge: the card of the slot comes back, the Game Studio is off.
		if (had_cartridge && !IsGameStudio(device))
		{
			Host::RemoveBaseSettingValue(CONFIG_SECTION, deviceKey().c_str());
			set_string("GameStudioMode", "disabled");
		}

		if (device == Device::None)
			set_bool(cardKey("Enable"), false);
		else if (info.flags & McdSlots::DEV_CARD)
		{
			set_string(deviceKey(), info.config_name);
			set_bool(cardKey("Enable"), true);
			m_device = device;
			pickCardFile();
		}
		else if (IsGameStudio(device))
		{
			set_string(deviceKey(), info.config_name);
			set_string("GameStudioMode", (device == Device::GamesToGo) ? "games-to-go" : "normal");
		}
	}
	else
	{
		if (device == Device::None)
			set_bool(cardKey("Enable"), false);
		else
		{
			set_string(deviceKey(), info.config_name);
			set_bool(cardKey("Enable"), true);
			m_device = device;
			pickCardFile();
		}
	}

	Host::CommitBaseSettingChanges();
	g_emu_thread->applySettings();

	m_device = device;
	const bool has_multitap = (info.flags & McdSlots::DEV_MULTITAP) != 0;
	if (m_mtap_slot < 0 && (had_multitap || has_multitap))
	{
		// The list of the window changes (slots A-D, what they accept), it rebuilds this page too.
		QTimer::singleShot(0, m_dialog, [dialog = m_dialog, port = m_port]() { dialog->onMemoryCardMultitapChanged(port); });
		return;
	}

	updatePage();
	emit descriptionChanged();
}

void MemoryCardDeviceWidget::updatePage()
{
	const McdSlots::DeviceInfo& info = McdSlots::GetDeviceInfo(m_device);
	if (info.flags & McdSlots::DEV_CARD)
	{
		m_pages->setCurrentIndex(PAGE_CARD);
		m_pocketstation_bindings->setVisible(m_device == Device::PocketStation);
		refreshCards();
	}
	else if (info.flags & McdSlots::DEV_MULTITAP)
	{
		QString text = tr("Four memory card slots, %1-A to %1-D, are listed below this one. Slot %1-A uses the memory card "
						  "that was in this slot. The multitap of the memory cards is separate from the one of the controllers.")
						   .arg(m_port + 1);
		if (m_device == Device::MultitapPS1)
			text += QStringLiteral("\n\n") + tr("Its slots only take PS1 memory cards and PocketStations. PS2 games don't support "
												 "this multitap and only reach slot %1-A.")
												  .arg(m_port + 1);
		else
			text += QStringLiteral("\n\n") + tr("Its slots take PS2 and PS1 memory cards and PocketStations.");
		m_multitap_label->setText(text);
		m_pages->setCurrentIndex(PAGE_MULTITAP);
	}
	else if (IsGameStudio(m_device))
	{
		m_cartridge_label->setText((m_device == Device::GamesToGo) ?
									   tr("Datel's 512 KB flash cartridge for the Game Studio. A file that doesn't exist is an "
										  "empty cartridge, it is created when the disc writes to it.") :
									   tr("A GB cartridge in the Datel Game Studio adapter. Its save is kept in the memory card "
										  "folder."));
		QSignalBlocker sb(m_cartridge_file);
		m_cartridge_file->setText(QString::fromStdString(GetString("GameStudioFile")));
		m_pages->setCurrentIndex(PAGE_CARTRIDGE);
	}
	else
	{
		m_pages->setCurrentIndex(PAGE_NONE);
	}
}

// A PS1 card or PocketStation needs a PS1 file, a PS2 card a PS2 file. When the kind changes, the slot gets the first
// file of the new kind that no other slot uses, or a new one named after the slot. The game then sees the new card.
void MemoryCardDeviceWidget::pickCardFile()
{
	const bool want_ps1 = (McdSlots::GetDeviceInfo(m_device).flags & McdSlots::DEV_CARD_PS1_FILE) != 0;
	const std::string current = GetCardFilename(m_port, m_mtap_slot);
	const std::optional<AvailableMcdInfo> current_info = FileMcd_GetCardInfo(current);
	if (current_info.has_value() ? ((current_info->file_type == MemoryCardFileType::PS1) == want_ps1) : !want_ps1)
		return; // A missing file is created as a PS2 card.

	const std::string own_key = cardKey("Filename");
	std::vector<std::string> used;
	for (u32 port = 0; port < 2; port++)
	{
		for (s32 slot = 0; slot < 4; slot++)
		{
			if (CardKey(port, slot, "Filename") != own_key && GetCardEnabled(port, slot))
				used.push_back(GetCardFilename(port, slot));
		}
	}

	std::string name;
	for (const AvailableMcdInfo& card : FileMcd_GetAvailableCards(true))
	{
		if (card.type == MemoryCardType::File && (card.file_type == MemoryCardFileType::PS1) == want_ps1 &&
			std::find(used.begin(), used.end(), card.name) == used.end())
		{
			name = card.name;
			break;
		}
	}

	if (name.empty())
	{
		std::string base = FileMcd_GetDefaultName(CombinedSlot(m_port, m_mtap_slot));
		base.erase(base.rfind('.'));
		const char* ext = want_ps1 ? ".mcr" : ".ps2";
		name = base + ext;
		for (int i = 2; FileMcd_GetCardInfo(name).has_value(); i++)
			name = fmt::format("{}-{}{}", base, i, ext);

		if (!FileMcd_CreateNewCard(name, MemoryCardType::File, want_ps1 ? MemoryCardFileType::PS1 : MemoryCardFileType::PS2_8MB))
			return; // The warning on the page says that the file doesn't fit.
	}

	Host::SetBaseStringSettingValue(CONFIG_SECTION, own_key.c_str(), name.c_str());
}

// The buttons where they are on the PocketStation: the directions on the left, the action button on the right, and the
// eject button (takes it out of the slot to play in the hand, or puts it back) below it. Compact, so the list of cards
// above keeps most of the height.
QWidget* MemoryCardDeviceWidget::createPocketStationBindings(QWidget* parent)
{
	QGroupBox* box = new QGroupBox(tr("PocketStation Buttons"), parent);
	box->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
	QVBoxLayout* box_layout = new QVBoxLayout(box);
	box_layout->setSpacing(4);
	QGridLayout* grid = new QGridLayout();
	grid->setVerticalSpacing(2);
	grid->setHorizontalSpacing(8);
	box_layout->addLayout(grid);

	const std::string section = PocketStation::GetConfigSection(CombinedSlot(m_port, m_mtap_slot));
	const auto add = [box, grid, &section](u32 bind, int row, int col) {
		const InputBindingInfo& bi = PocketStation::GetBindings()[bind];
		QWidget* cell = new QWidget(box);
		QHBoxLayout* cell_layout = new QHBoxLayout(cell);
		cell_layout->setContentsMargins(0, 0, 0, 0);
		cell_layout->setSpacing(4);
		QLabel* label = new QLabel(qApp->translate("PocketStation", bi.display_name), cell);
		label->setMinimumWidth(label->fontMetrics().horizontalAdvance(QStringLiteral("Action")));
		label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
		InputBindingWidget* widget = new InputBindingWidget(cell);
		widget->setMinimumWidth(130);
		widget->initialize(nullptr, bi.bind_type, section, bi.name);
		cell_layout->addWidget(label);
		cell_layout->addWidget(widget, 1);
		grid->addWidget(cell, row, col);
	};

	add(PocketStation::BIND_UP, 0, 1);
	add(PocketStation::BIND_LEFT, 1, 0);
	add(PocketStation::BIND_RIGHT, 1, 2);
	add(PocketStation::BIND_DOWN, 2, 1);
	add(PocketStation::BIND_ACTION, 1, 4);
	add(PocketStation::BIND_EJECT, 2, 4);
	grid->setColumnMinimumWidth(3, 20);
	grid->setColumnStretch(5, 1);

	QPushButton* clear = new QPushButton(QIcon::fromTheme(QStringLiteral("delete-bin-line")), tr("Clear Bindings"), box);
	connect(clear, &QPushButton::clicked, box, [box]() {
		for (InputBindingWidget* widget : box->findChildren<InputBindingWidget*>())
			widget->clearBinding();
	});
	grid->addWidget(clear, 0, 4);

	QLabel* note = new QLabel(tr("It starts in the slot. Eject takes it out to play in the hand (the console doesn't see it then), "
								 "pressing it again puts it back. The screen is shown on the OSD, the BIOS is set on the Firmware page."),
		box);
	note->setWordWrap(true);
	box_layout->addWidget(note);
	return box;
}

void MemoryCardDeviceWidget::refreshCards()
{
	const bool want_ps1 = (McdSlots::GetDeviceInfo(m_device).flags & McdSlots::DEV_CARD_PS1_FILE) != 0;
	const QString current = QString::fromStdString(GetCardFilename(m_port, m_mtap_slot));

	QSignalBlocker sb(m_card_list);
	m_card_list->clear();
	for (const AvailableMcdInfo& card : FileMcd_GetAvailableCards(true))
	{
		const bool is_ps1 = (card.file_type == MemoryCardFileType::PS1);
		if (is_ps1 != want_ps1)
			continue;

		const QString name = QString::fromStdString(card.name);
		QString text = name;
		if (card.type == MemoryCardType::Folder)
			text += tr(" (folder)");
		else
			text += QStringLiteral(" (%1 KB)").arg(card.size / 1024);
		if (!card.formatted)
			text += tr(", not formatted");

		QListWidgetItem* item = new QListWidgetItem(QIcon::fromTheme(QStringLiteral("memcard-line")), text, m_card_list);
		item->setData(Qt::UserRole, name);
		if (name == current)
			item->setSelected(true);
	}

	updateCardWarning();
}

void MemoryCardDeviceWidget::updateCardWarning()
{
	const bool want_ps1 = (McdSlots::GetDeviceInfo(m_device).flags & McdSlots::DEV_CARD_PS1_FILE) != 0;
	const std::string filename = GetCardFilename(m_port, m_mtap_slot);
	const std::optional<AvailableMcdInfo> info = FileMcd_GetCardInfo(filename);

	QString warning;
	if (!info.has_value())
		warning = tr("The file %1 doesn't exist, PCSX2 creates a PS2 memory card with this name. Pick a card above.")
					  .arg(QString::fromStdString(filename));
	else if ((info->file_type == MemoryCardFileType::PS1) != want_ps1)
		warning = want_ps1 ? tr("%1 is a PS2 memory card, it is used as one. Pick a PS1 memory card above.").arg(QString::fromStdString(filename)) :
							 tr("%1 is a PS1 memory card, it is used as one. Pick a PS2 memory card above.").arg(QString::fromStdString(filename));

	m_card_warning->setText(warning);
	m_card_warning->setVisible(!warning.isEmpty());
}

void MemoryCardDeviceWidget::onCardSelected()
{
	const QList<QListWidgetItem*> selected = m_card_list->selectedItems();
	if (selected.isEmpty())
		return;

	const std::string name = selected.first()->data(Qt::UserRole).toString().toStdString();
	Host::SetBaseStringSettingValue(CONFIG_SECTION, cardKey("Filename").c_str(), name.c_str());
	Host::SetBaseBoolSettingValue(CONFIG_SECTION, cardKey("Enable").c_str(), true);
	Host::CommitBaseSettingChanges();
	g_emu_thread->applySettings();
	updateCardWarning();
}

void MemoryCardDeviceWidget::onCreateClicked()
{
	MemoryCardCreateDialog dialog(QtUtils::GetRootWidget(this));
	if (dialog.exec() == QDialog::Accepted)
		refreshCards();
}

void MemoryCardDeviceWidget::onBrowseCartridgeClicked()
{
	const QString filter = tr("GB ROMs (*.gb *.gbc *.roc)");
	const QString old_path = m_cartridge_file->text();
	// A Games-to-Go cartridge can be a new file.
	const QString path = QDir::toNativeSeparators((m_device == Device::GamesToGo) ?
		QFileDialog::getSaveFileName(QtUtils::GetRootWidget(this), tr("Select Cartridge File"), old_path, filter, nullptr,
			QFileDialog::DontConfirmOverwrite) :
		QFileDialog::getOpenFileName(QtUtils::GetRootWidget(this), tr("Select Cartridge File"), old_path, filter));
	if (path.isEmpty())
		return;

	m_cartridge_file->setText(path);
	onCartridgeEdited();
}

void MemoryCardDeviceWidget::onCartridgeEdited()
{
	Host::SetBaseStringSettingValue(CONFIG_SECTION, "GameStudioFile", m_cartridge_file->text().toStdString().c_str());
	Host::CommitBaseSettingChanges();
	g_emu_thread->applySettings();
}

#include "moc_MemoryCardDeviceWidget.cpp"
