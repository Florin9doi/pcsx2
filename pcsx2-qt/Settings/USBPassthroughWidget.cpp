// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Settings/USBPassthroughWidget.h"
#include "Settings/ControllerSettingsWindow.h"

#include "pcsx2/USB/USB.h"
#include "pcsx2/USB/usb-passthrough/usb-passthrough.h"

#include <QtCore/QSignalBlocker>
#include <QtWidgets/QHBoxLayout>
#include <QtWidgets/QHeaderView>
#include <QtWidgets/QLabel>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QTreeWidget>
#include <QtWidgets/QVBoxLayout>

using usb_passthrough::HostDevice;
using usb_passthrough::PassthroughDevice;

enum Column
{
	COLUMN_NAME,
	COLUMN_ID,
	COLUMN_LOCATION,
	COLUMN_SPEED,
	COLUMN_COUNT
};

enum Role
{
	ROLE_ID = Qt::UserRole,
	ROLE_ACCESSIBLE,
	ROLE_PRESENT,
};

USBPassthroughWidget::USBPassthroughWidget(ControllerSettingsWindow* dialog, std::string config_section, QWidget* parent)
	: QWidget(parent)
	, m_dialog(dialog)
	, m_config_section(std::move(config_section))
	, m_config_key(USB::GetConfigSubKey(PassthroughDevice::TYPE_NAME, PassthroughDevice::DEVICE_KEY))
{
	QVBoxLayout* layout = new QVBoxLayout(this);

	QLabel* description = new QLabel(tr("The PS2 gets the selected USB device of this computer, as if it was plugged into the "
										"console. The computer can't use the device while the game runs. If it isn't there, "
										"it is plugged in as soon as it appears."),
		this);
	description->setWordWrap(true);
	layout->addWidget(description);

	m_devices = new QTreeWidget(this);
	m_devices->setColumnCount(COLUMN_COUNT);
	m_devices->setHeaderLabels({tr("Device"), tr("ID"), tr("Port"), tr("Speed")});
	m_devices->setRootIsDecorated(false);
	m_devices->setUniformRowHeights(true);
	m_devices->setSelectionMode(QAbstractItemView::SingleSelection);
	m_devices->header()->setSectionResizeMode(COLUMN_NAME, QHeaderView::Stretch);
	m_devices->header()->setStretchLastSection(false);
	for (int i = COLUMN_ID; i < COLUMN_COUNT; i++)
		m_devices->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
	layout->addWidget(m_devices, 1);

	m_hint = new QLabel(this);
	m_hint->setWordWrap(true);
	m_hint->setTextInteractionFlags(Qt::TextSelectableByMouse);
	layout->addWidget(m_hint);

	QPushButton* refresh = new QPushButton(QIcon::fromTheme(QStringLiteral("refresh-line")), tr("Refresh"), this);
	QPushButton* none = new QPushButton(tr("Disconnect"), this);
	none->setToolTip(tr("Connects no device to the port."));
	QHBoxLayout* buttons = new QHBoxLayout();
	buttons->addWidget(refresh);
	buttons->addStretch(1);
	buttons->addWidget(none);
	layout->addLayout(buttons);

	connect(refresh, &QPushButton::clicked, this, &USBPassthroughWidget::refreshDevices);
	connect(none, &QPushButton::clicked, this, [this]() {
		m_devices->clearSelection();
		m_dialog->setStringValue(m_config_section.c_str(), m_config_key.c_str(), "");
		updateHint();
	});
	connect(m_devices, &QTreeWidget::itemSelectionChanged, this, &USBPassthroughWidget::onSelectionChanged);

	refreshDevices();
}

USBPassthroughWidget::~USBPassthroughWidget() = default;

void USBPassthroughWidget::refreshDevices()
{
	const QSignalBlocker sb(m_devices);
	m_devices->clear();

	const std::string current = m_dialog->getStringValue(m_config_section.c_str(), m_config_key.c_str(), "");
	u16 current_vid = 0, current_pid = 0;
	std::string current_location;
	const bool has_current = usb_passthrough::ParseDeviceId(current, &current_vid, &current_pid, &current_location);

	QTreeWidgetItem* selected = nullptr;
	QTreeWidgetItem* same_kind = nullptr;
	for (const HostDevice& hd : usb_passthrough::GetHostDevices())
	{
		QTreeWidgetItem* item = new QTreeWidgetItem(m_devices);
		item->setText(COLUMN_NAME, hd.name.empty() ? tr("Unknown Device") : QString::fromStdString(hd.name));
		item->setText(COLUMN_ID, QStringLiteral("%1:%2").arg(hd.vendor_id, 4, 16, QLatin1Char('0')).arg(hd.product_id, 4, 16, QLatin1Char('0')));
		item->setText(COLUMN_LOCATION, QString::fromStdString(hd.location));
		item->setText(COLUMN_SPEED, QString::fromUtf8(hd.speed));
		item->setData(COLUMN_NAME, ROLE_ID, QString::fromStdString(hd.id));
		item->setData(COLUMN_NAME, ROLE_ACCESSIBLE, hd.accessible);
		item->setData(COLUMN_NAME, ROLE_PRESENT, true);
		if (!hd.accessible)
		{
			item->setIcon(COLUMN_NAME, QIcon::fromTheme(QStringLiteral("warning-line")));
			item->setToolTip(COLUMN_NAME, tr("PCSX2 has no permission to use this device."));
		}

		if (hd.id == current)
			selected = item;
		else if (has_current && !same_kind && hd.vendor_id == current_vid && hd.product_id == current_pid)
			same_kind = item;
	}

	// The device in another port is used when the one of the setting isn't there, show that one.
	if (!selected)
		selected = same_kind;

	if (!selected && has_current)
	{
		QTreeWidgetItem* item = new QTreeWidgetItem();
		item->setText(COLUMN_NAME, tr("Not connected"));
		item->setText(COLUMN_ID, QStringLiteral("%1:%2").arg(current_vid, 4, 16, QLatin1Char('0')).arg(current_pid, 4, 16, QLatin1Char('0')));
		item->setText(COLUMN_LOCATION, QString::fromStdString(current_location));
		item->setData(COLUMN_NAME, ROLE_ID, QString::fromStdString(current));
		item->setData(COLUMN_NAME, ROLE_ACCESSIBLE, true);
		item->setData(COLUMN_NAME, ROLE_PRESENT, false);
		item->setIcon(COLUMN_NAME, QIcon::fromTheme(QStringLiteral("close-line")));
		m_devices->insertTopLevelItem(0, item);
		selected = item;
	}

	if (selected)
	{
		m_devices->setCurrentItem(selected);
		selected->setSelected(true);
	}

	updateHint();
}

void USBPassthroughWidget::onSelectionChanged()
{
	const QList<QTreeWidgetItem*> items = m_devices->selectedItems();
	if (items.isEmpty())
		return;

	const std::string id = items.front()->data(COLUMN_NAME, ROLE_ID).toString().toStdString();
	m_dialog->setStringValue(m_config_section.c_str(), m_config_key.c_str(), id.c_str());
	updateHint();
}

void USBPassthroughWidget::updateHint()
{
	const QList<QTreeWidgetItem*> items = m_devices->selectedItems();
	if (items.isEmpty())
	{
		m_hint->setText(tr("No device is selected."));
		return;
	}

	const QTreeWidgetItem* item = items.front();
	if (!item->data(COLUMN_NAME, ROLE_PRESENT).toBool())
	{
		m_hint->setText(tr("This device isn't plugged into the computer."));
		return;
	}
	if (item->data(COLUMN_NAME, ROLE_ACCESSIBLE).toBool())
	{
		m_hint->setText(tr("The device is ready."));
		return;
	}

#if defined(__linux__)
	const QStringList id = item->text(COLUMN_ID).split(QLatin1Char(':'));
	m_hint->setText(tr("PCSX2 has no permission to use this device. A udev rule gives it to the logged-in user, e.g. this line "
					   "in /etc/udev/rules.d/70-pcsx2-usb.rules:\n\n"
					   "SUBSYSTEM==\"usb\", ATTR{idVendor}==\"%1\", ATTR{idProduct}==\"%2\", TAG+=\"uaccess\"\n\n"
					   "Then run \"sudo udevadm control --reload\" and plug the device in again.")
			.arg(id.value(0), id.value(1)));
#elif defined(_WIN32)
	m_hint->setText(tr("PCSX2 can't open this device. Install the WinUSB driver for it, e.g. with Zadig. Windows can't use the "
					   "device with its own driver meanwhile."));
#else
	m_hint->setText(tr("PCSX2 can't open this device. It may be in use by a driver of the system."));
#endif
}

#include "moc_USBPassthroughWidget.cpp"
