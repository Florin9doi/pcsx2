// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "pcsx2/SIO/Memcard/MemoryCardSlots.h"

#include <QtGui/QIcon>
#include <QtWidgets/QWidget>

#include <string>

class ControllerSettingsWindow;
class QComboBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPushButton;
class QStackedWidget;

// Page of the controller settings for a memory card slot of the console, or for a slot of a multitap in it. Uses the
// keys of the Memory Cards settings page (SlotN_Filename, SlotN_Enable, ...), the Game Studio keys (GameStudioMode,
// GameStudioFile, only set here), and SlotN_Device, SlotN_Multitap and MultitapN_SlotM_Device (see McdSlots).
// Always edits the global settings, not an input profile. A PocketStation also gets its bindings here, in the section
// PocketStation::GetConfigSection() of the slot.
class MemoryCardDeviceWidget final : public QWidget
{
	Q_OBJECT

public:
	// mtap_slot: -1 for the slot of the console, 0-3 for the slots A-D of the multitap in it.
	MemoryCardDeviceWidget(QWidget* parent, ControllerSettingsWindow* dialog, u32 port, s32 mtap_slot);
	~MemoryCardDeviceWidget();

	QIcon getIcon() const;
	QString getTitle() const;
	QString getDeviceName() const;

	// What the settings say is plugged into a slot, used for the list of the window too.
	static McdSlots::Device ReadDevice(u32 port, s32 mtap_slot);
	static McdSlots::Device ReadMultitap(u32 port);

Q_SIGNALS:
	void multitapChanged(u32 port);
	void descriptionChanged();

protected:
	void showEvent(QShowEvent* event) override;

private Q_SLOTS:
	void onDeviceChanged(int index);
	void onCardSelected();
	void onCreateClicked();
	void onBrowseCartridgeClicked();
	void onCartridgeEdited();

private:
	void populateDevices();
	void updatePage();
	void pickCardFile();
	void refreshCards();
	void updateCardWarning();
	QWidget* createPocketStationBindings(QWidget* parent);

	u32 getAccepts() const;
	std::string cardKey(const char* name) const;
	std::string deviceKey() const;

	ControllerSettingsWindow* m_dialog;
	u32 m_port;
	s32 m_mtap_slot;
	McdSlots::Device m_device = McdSlots::Device::None;

	QComboBox* m_device_combo = nullptr;
	QStackedWidget* m_pages = nullptr;
	QLabel* m_none_label = nullptr;
	QListWidget* m_card_list = nullptr;
	QLabel* m_card_warning = nullptr;
	QPushButton* m_create_button = nullptr;
	QWidget* m_pocketstation_bindings = nullptr;
	QLabel* m_multitap_label = nullptr;
	QLineEdit* m_cartridge_file = nullptr;
	QLabel* m_cartridge_label = nullptr;
};
