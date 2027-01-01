// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "Common.h"
#include "FireWire/Devices/KonamiPython1.h"
#include "IopDma.h"
#include "Recording/InputRecording.h"
#include "SIO/GameStudio/GameStudio.h"
#include "SIO/Memcard/MemoryCardProtocol.h"
#include "SIO/Memcard/MemoryCardSlots.h"
#include "SIO/Memcard/PocketStation.h"
#include "SIO/Multitap/MultitapProtocol.h"
#include "SIO/Pad/Pad.h"
#include "SIO/Pad/PadBase.h"
#include "SIO/Pad/PadDVDRemoteControl.h"
#include "SIO/Pad/PadIMode.h"
#include "SIO/Sio.h"
#include "SIO/Sio2.h"
#include "SIO/SioTypes.h"
#include "StateWrapper.h"

#define SIO2LOG_ENABLE 0
#define Sio2Log if (SIO2LOG_ENABLE) DevCon

std::deque<u8> g_Sio2FifoIn;
std::deque<u8> g_Sio2FifoOut;

Sio2 g_Sio2;

namespace
{
	static constexpr u32 PYTHON1_SIO2_LOG_LIMIT = 8192;
	u32 s_python1_sio2_log_count = 0;

	bool IsPython1P1IOSerialMode()
	{
		return FireWire::Devices::IsKonamiPython1P1IOSerialMode();
	}

	bool ShouldLogPython1Sio2Port2()
	{
		if (s_python1_sio2_log_count >= PYTHON1_SIO2_LOG_LIMIT)
			return false;

		if (!IsPython1P1IOSerialMode())
			return false;

		s_python1_sio2_log_count++;
		return true;
	}
} // namespace

Sio2::Sio2() = default;
Sio2::~Sio2() = default;

bool Sio2::Initialize()
{
	this->SoftReset();

	for (size_t i = 0; i < CmdQueue.size(); i++)
	{
		CmdQueue[i] = 0;
	}

	for (size_t i = 0; i < PortCtrl0.size(); i++)
	{
		PortCtrl0[i] = 0;
		PortCtrl1[i] = 0;
	}

	dataIn = 0;
	dataOut = 0;
	SetCtrl(Sio2Ctrl::SIO2MAN_RESET);
	SetCmdStat(CmdStat::DISCONNECTED);
	PortStat = PortStat::DEFAULT;
	FifoStat = FifoStat::DEFAULT;
	FifoTxPos = 0;
	FifoRxPos = 0;
	iStat = 0;

	port = 0;

	while (!g_Sio2FifoOut.empty())
	{
		g_Sio2FifoOut.pop_front();
	}

	for (int i = 0; i < 2; i++)
	{
		for (int j = 0; j < 4; j++)
		{
			mcds[i][j].term = 0x55;
			mcds[i][j].port = i;
			mcds[i][j].slot = j;
			mcds[i][j].FLAG = 0x08;
			mcds[i][j].autoEjectTicks = 0;
		}
	}

	mcd = &mcds[0][0];
	GameStudio::Reset();
	PocketStation::Reset();
	return true;
}

bool Sio2::Shutdown()
{
	GameStudio::Reset();
	PocketStation::Reset();
	PocketStation::Shutdown();
	return true;
}

void Sio2::SoftReset()
{
	queueRead = false;
	queuePosition = 0;
	commandLength = 0;
	processedLength = 0;
	// Clear dmaBlockSize, in case the next SIO2 command is not sent over DMA11.
	dmaBlockSize = 0;
	queueComplete = false;

	// Anything in g_Sio2FifoIn which was not necessary to consume should be cleared out prior to the next SIO2 cycle.
	while (!g_Sio2FifoIn.empty())
	{
		g_Sio2FifoIn.pop_front();
	}

	// cmd_stat should always be reassembled based on the devices being probed by the packet.
	CmdStat = 0;
}

void Sio2::Interrupt()
{
	if (!iStat)
		iopIntcIrq(17);
	else
		DevCon.Warning("Nearly sent double SIO2 IRQ");

	iStat |= 1;
}

void Sio2::SetCtrl(u32 value)
{
	this->ctrl = value;

	if (this->ctrl & Sio2Ctrl::START_TRANSFER)
	{
		Interrupt();
	}
}

void Sio2::SetCmd(size_t position, u32 value)
{
	this->CmdQueue[position] = value;

	if (position == 0)
	{
		SoftReset();
	}
}

void Sio2::SetCmdStat(u32 value)
{
	this->CmdStat = value;
}

void Sio2::Pad()
{
	MultitapProtocol& mtap = g_MultitapArr.at(port);
	PadBase* pad = Pad::GetPad(port, mtap.GetPadSlot());

	// Update the third nibble with which ports have been accessed
	if (this->CmdStat & CmdStat::ONE_PORT_OPEN)
	{
		this->CmdStat &= ~(CmdStat::ONE_PORT_OPEN);
		this->CmdStat |= CmdStat::TWO_PORTS_OPEN;
	}
	else
	{
		this->CmdStat |= CmdStat::ONE_PORT_OPEN;
	}

	// This bit is always set, whether the pad is present or missing
	this->CmdStat |= CmdStat::NO_DEVICES_MISSING;

	// If the currently accessed pad is missing, also tick those bits. The i-mode adaptor doesn't answer to pad commands.
	if (pad->GetType() == Pad::ControllerType::NotConnected || pad->GetType() == Pad::ControllerType::IMode ||
		pad->ejectTicks)
	{
		if (!port)
		{
			this->CmdStat |= CmdStat::PORT_1_MISSING;
		}
		else
		{
			this->CmdStat |= CmdStat::PORT_2_MISSING;
		}
	}

	g_Sio2FifoOut.push_back(0xff);
	pad->SoftReset();

	// Then for every byte in g_Sio2FifoIn, pass to PAD and see what it kicks back to us.
	while (!g_Sio2FifoIn.empty())
	{
		// If the pad is "ejected", respond with nothing
		if (pad->ejectTicks)
		{
			g_Sio2FifoIn.pop_front();
			g_Sio2FifoOut.push_back(0xff);
		}
		// Else, actually forward to the pad.
		else
		{
			const u8 commandByte = g_Sio2FifoIn.front();
			g_Sio2FifoIn.pop_front();
			const u8 responseByte = pad->SendCommandByte(commandByte);
			g_Sio2FifoOut.push_back(responseByte);
		}
	}

	// Games find out this way that a controller has no configuration mode.
	if (!pad->ejectTicks && pad->IsCommandRejected())
		this->CmdStat |= port ? CmdStat::PORT_2_MISSING : CmdStat::PORT_1_MISSING;

	// If the pad is "ejected", then decrement one tick.
	// This needs to happen AFTER anything else which might
	// consider if the pad is "ejected"!
	if (pad->ejectTicks)
	{
		pad->ejectTicks -= 1;
	}
}

void Sio2::Multitap()
{
	const u8 commandByte = g_Sio2FifoIn.empty() ? 0xff : g_Sio2FifoIn.front();
	// One multitap for the pads and the memory cards, see MultitapProtocol.cpp.
	const bool multitapEnabled = McdSlots::IsMultitapPresent(this->port);
	const u8 selectByte = g_Sio2FifoIn.size() > 1 ? g_Sio2FifoIn[1] : 0xff;
	if (this->port == 1 && ShouldLogPython1Sio2Port2())
		DevCon.WriteLn("Python1 SIO2: port2 multitap cmd=0x%02x arg=0x%02x enabled=%u current_mc_slot=%u",
			commandByte, selectByte, multitapEnabled ? 1 : 0, g_MultitapArr.at(this->port).GetMemcardSlot());
	
	// Update the third nibble with which ports have been accessed
	if (this->CmdStat & CmdStat::ONE_PORT_OPEN)
	{
		this->CmdStat &= ~(CmdStat::ONE_PORT_OPEN);
		this->CmdStat |= CmdStat::TWO_PORTS_OPEN;
	}
	else
	{
		this->CmdStat |= CmdStat::ONE_PORT_OPEN;
	}

	// This bit is always set, whether the pad is present or missing
	this->CmdStat |= CmdStat::NO_DEVICES_MISSING;

	// If the currently accessed multitap is missing, also tick those bits.
	// MTAPMAN is special though.
	// 
	// For PADMAN and pads, the bits represented by PORT_1_MISSING and PORT_2_MISSING
	// are always faithful - suppose your game only opened port 2 for some reason,
	// then a disconnect value would look like 0x0002D100.
	//
	// MTAPMAN however does not check the bit set by 0x00020000. It only checks the bit
	// set by 0x00010000. So even if port 2 is being addressed, cmd stat should be 0x0001D100
	// (or 0x0001D200 if there are both ports being accessed in that packet).
	if (!multitapEnabled)
	{
		this->CmdStat |= CmdStat::PORT_1_MISSING;
	}

	g_MultitapArr.at(this->port).SendToMultitap();
}

void Sio2::Infrared()
{
	PadBase* pad = Pad::GetPad(port, g_MultitapArr.at(port).GetPadSlot());
	const bool is_remote = (pad->GetType() == Pad::ControllerType::DVDRemoteControl);
	if (is_remote && !pad->ejectTicks)
	{
		SetCmdStat(CmdStat::CONNECTED);
		g_Sio2FifoOut.push_back(0xff);
		pad->SoftReset();

		while (!g_Sio2FifoIn.empty())
		{
			g_Sio2FifoOut.push_back(static_cast<PadDVDRemoteControl*>(pad)->SendInfraredCommandByte(g_Sio2FifoIn.front()));
			g_Sio2FifoIn.pop_front();
		}
		return;
	}

	// The driver of the remote control doesn't poll the pads.
	if (is_remote && pad->ejectTicks)
		pad->ejectTicks--;

	SetCmdStat(CmdStat::DISCONNECTED);

	g_Sio2FifoIn.pop_front();
	const u8 responseByte = 0xff;

	while (g_Sio2FifoOut.size() < commandLength)
	{
		g_Sio2FifoOut.push_back(responseByte);
	}
}

void Sio2::IMode()
{
	PadBase* pad = Pad::GetPad(port, g_MultitapArr.at(port).GetPadSlot());

	std::vector<u8> command = {SioMode::IMODE};
	command.insert(command.end(), g_Sio2FifoIn.begin(), g_Sio2FifoIn.end());
	g_Sio2FifoIn.clear();
	std::vector<u8> response(command.size(), 0xff);

	if (pad->GetType() == Pad::ControllerType::IMode)
	{
		SetCmdStat(CmdStat::CONNECTED);
		static_cast<PadIMode*>(pad)->Transact(command, response);
	}
	else
	{
		SetCmdStat(CmdStat::DISCONNECTED);
	}

	g_Sio2FifoOut.insert(g_Sio2FifoOut.end(), response.begin(), response.end());
}

void Sio2::Memcard()
{
	MultitapProtocol& mtap = g_MultitapArr.at(this->port);
	const u8 commandByte = g_Sio2FifoIn.empty() ? 0xff : g_Sio2FifoIn.front();
	const u32 python1_p1io_latch = this->port == 1 ? FireWire::Devices::GetKonamiPython1P1IOLatchByte() : 0;
	const bool python1_memcard = this->port == 1 && IsPython1P1IOSerialMode();
	// Without a PS2 multitap only slot A can be reached. Slots B-D without a card multitap setting have no card.
	const u8 mtap_memcard_slot = McdSlots::IsMultitapPresent(this->port) ? mtap.GetMemcardSlot() : 0;
	const u8 memcard_slot = python1_memcard ? static_cast<u8>(FireWire::Devices::GetKonamiPython1P1IOMemcardSlot()) : mtap_memcard_slot;
	const bool python1_unimplemented_reader = python1_memcard && memcard_slot != 0;
	if (this->port == 1 && ShouldLogPython1Sio2Port2())
		DevCon.WriteLn("Python1 SIO2: port2 memcard cmd=0x%02x mtap_slot=%u selected_slot=%u p1io_latch=0x%02x present=%u",
			commandByte, mtap.GetMemcardSlot(), memcard_slot, python1_p1io_latch,
			!python1_unimplemented_reader && mcds[port][memcard_slot].IsPresent() ? 1 : 0);

	mcd = &mcds[port][memcard_slot];
	if (python1_unimplemented_reader)
	{
		SetCmdStat(CmdStat::DISCONNECTED);
		g_Sio2FifoOut.push_back(0xff);

		while (!g_Sio2FifoIn.empty())
		{
			g_Sio2FifoIn.pop_front();
			g_Sio2FifoOut.push_back(0xff);
		}

		return;
	}

	// Check if auto ejection is active. If so, set cmd stat to DISCONNECTED,
	// and zero out the fifo to simulate dead air over the wire.
	if (mcd->autoEjectTicks)
	{
		SetCmdStat(CmdStat::DISCONNECTED);
		g_Sio2FifoOut.push_back(0xff); // Because Sio2::Write pops the first g_Sio2FifoIn member

		while (!g_Sio2FifoIn.empty())
		{
			g_Sio2FifoIn.pop_front();
			g_Sio2FifoOut.push_back(0xff);
		}

		return;
	}

	// An emulated PocketStation answers everything itself, byte by byte, like on the console.
	if (PocketStation::IsLLE(port, memcard_slot))
	{
		SetCmdStat(PocketStation::Transfer(port, memcard_slot, g_Sio2FifoIn, g_Sio2FifoOut) ? CmdStat::CONNECTED :
																						   CmdStat::DISCONNECTED);
		return;
	}

	// Only a PocketStation answers its own commands, a PS1 or PS2 card doesn't react to them.
	if (PocketStation::IsCommand(commandByte) && !McdSlots::IsPocketStation(port, memcard_slot))
	{
		SetCmdStat(CmdStat::DISCONNECTED);
		g_Sio2FifoOut.push_back(0xff);

		while (!g_Sio2FifoIn.empty())
		{
			g_Sio2FifoIn.pop_front();
			g_Sio2FifoOut.push_back(0xff);
		}

		return;
	}

	SetCmdStat(mcd->IsPresent() ? CmdStat::CONNECTED : CmdStat::DISCONNECTED);

	g_Sio2FifoIn.pop_front();
	const u8 responseByte = mcd->IsPresent() ? 0x00 : 0xff;
	g_Sio2FifoOut.push_back(responseByte);
	// A PS1 card answers its commands with the FLAG byte, like on SIO0. mcman only reads the card again when bit 3
	// (new card) is set, otherwise it keeps what it read before, also after the card was swapped.
	const bool ps1Command = (commandByte == MemcardCommand::PS1_READ || commandByte == MemcardCommand::PS1_STATE ||
							 commandByte == MemcardCommand::PS1_WRITE);
	g_Sio2FifoOut.push_back((ps1Command && mcd->IsPresent()) ? mcd->FLAG : responseByte);
	u8 ps1Input = 0;
	u8 ps1Output = 0;

	switch (commandByte)
	{
		case MemcardCommand::PROBE:
			g_MemoryCardProtocol.Probe();
			break;
		case MemcardCommand::UNKNOWN_WRITE_DELETE_END:
			g_MemoryCardProtocol.UnknownWriteDeleteEnd();
			break;
		case MemcardCommand::SET_ERASE_SECTOR:
		case MemcardCommand::SET_WRITE_SECTOR:
		case MemcardCommand::SET_READ_SECTOR:
			g_MemoryCardProtocol.SetSector();
			break;
		case MemcardCommand::GET_SPECS:
			g_MemoryCardProtocol.GetSpecs();
			break;
		case MemcardCommand::SET_TERMINATOR:
			g_MemoryCardProtocol.SetTerminator();
			break;
		case MemcardCommand::GET_TERMINATOR:
			g_MemoryCardProtocol.GetTerminator();
			break;
		case MemcardCommand::WRITE_DATA:
			g_MemoryCardProtocol.WriteData();
			break;
		case MemcardCommand::READ_DATA:
			g_MemoryCardProtocol.ReadData();
			break;
		case MemcardCommand::PS1_READ:
			g_MemoryCardProtocol.ResetPS1State();

			while (!g_Sio2FifoIn.empty())
			{
				ps1Input = g_Sio2FifoIn.front();
				ps1Output = g_MemoryCardProtocol.PS1Read(ps1Input);
				g_Sio2FifoIn.pop_front();
				g_Sio2FifoOut.push_back(ps1Output);
			}

			break;
		case MemcardCommand::PS1_STATE:
			g_MemoryCardProtocol.ResetPS1State();

			while (!g_Sio2FifoIn.empty())
			{
				ps1Input = g_Sio2FifoIn.front();
				ps1Output = g_MemoryCardProtocol.PS1State(ps1Input);
				g_Sio2FifoIn.pop_front();
				g_Sio2FifoOut.push_back(ps1Output);
			}

			break;
		case MemcardCommand::PS1_WRITE:
			g_MemoryCardProtocol.ResetPS1State();

			while (!g_Sio2FifoIn.empty())
			{
				ps1Input = g_Sio2FifoIn.front();
				ps1Output = g_MemoryCardProtocol.PS1Write(ps1Input);
				g_Sio2FifoIn.pop_front();
				g_Sio2FifoOut.push_back(ps1Output);
			}

			break;
		case MemcardCommand::POCKETSTATION_SET_50:
		case MemcardCommand::PS1_POCKETSTATION:
		case MemcardCommand::POCKETSTATION_PREPARE_EXEC:
		case MemcardCommand::POCKETSTATION_GET_INFO:
		case MemcardCommand::POCKETSTATION_FUNC_TO_HOST:
		case MemcardCommand::POCKETSTATION_FUNC_FROM_HOST:
		case MemcardCommand::POCKETSTATION_DOWNLOAD:
		case MemcardCommand::POCKETSTATION_COMFLAGS_123:
		case MemcardCommand::POCKETSTATION_COMFLAGS_0:
			PocketStation::Command(port, memcard_slot, commandByte, g_Sio2FifoIn, g_Sio2FifoOut);
			break;
		case MemcardCommand::READ_WRITE_END:
			g_MemoryCardProtocol.ReadWriteEnd();
			break;
		case MemcardCommand::ERASE_BLOCK:
			g_MemoryCardProtocol.EraseBlock();
			break;
		case MemcardCommand::UNKNOWN_BOOT:
			g_MemoryCardProtocol.UnknownBoot();
			break;
		case MemcardCommand::AUTH_XOR:
			g_MemoryCardProtocol.AuthXor();
			break;
		case MemcardCommand::AUTH_CRYPT1:
		case MemcardCommand::AUTH_CRYPT2:
			g_MemoryCardProtocol.AuthCrypt();
			break;
		case MemcardCommand::AUTH_RESET:
			g_MemoryCardProtocol.AuthReset();
			break;
		case MemcardCommand::AUTH_KEY_SELECT:
			g_MemoryCardProtocol.AuthKeySelect();
			break;
		default:
			Console.Warning("%s() Unhandled memcard command %02X, things are about to break!", __FUNCTION__, commandByte);
			break;
	}
}

void Sio2::Write(u8 data)
{
	Sio2Log.WriteLn("%s(%02X) SIO2 DATA Write", __FUNCTION__, data);

	if (!queueRead)
	{
		// No more queue positions to access, but the game is still sending us SIO2 writes. Lets ignore them.
		if (queuePosition > CmdQueue.size())
		{
			Console.Warning("%s(%02X) Received data after exhausting all queue entries!", __FUNCTION__, data);
			return;
		}

		const u32 currentCmd = CmdQueue[queuePosition];
		port = currentCmd & Sio2Cmd::PORT;
		commandLength = (currentCmd >> 8) & Sio2Cmd::COMMAND_LENGTH_MASK;
		queueRead = true;

		// The freshly read cmd position had a length of 0, so we are done handling SIO2 commands until
		// the next cmd writes.
		if (commandLength == 0)
		{
			queueComplete = true;
		}

		// If the prior command did not need to fully pop g_Sio2FifoIn, do so now,
		// so that the next command isn't trying to read the last command's leftovers.
		while (!g_Sio2FifoIn.empty())
		{
			g_Sio2FifoIn.pop_front();
		}
	}

	if (queueComplete)
	{
		return;
	}

	g_Sio2FifoIn.push_back(data);

	// We have received as many command bytes as we expect, and...
	//
	// ... These were from direct writes into IOP memory (DMA block size is zero when direct writes occur)
	// ... These were from SIO2 DMA (DMA block size is non-zero when SIO2 DMA occurs)
	if ((g_Sio2FifoIn.size() == g_Sio2.commandLength && g_Sio2.dmaBlockSize == 0) || g_Sio2FifoIn.size() == g_Sio2.dmaBlockSize)
	{
		// Go ahead and prep so the next write triggers a load of the new cmd value.
		g_Sio2.queueRead = false;
		g_Sio2.queuePosition++;

		// Check the SIO mode
		const u8 sioMode = g_Sio2FifoIn.front();


		// Bit 1 of the port is set for the memory card slots.
		if ((port & 2) && GameStudio::Transfer(port, g_Sio2FifoIn, g_Sio2FifoOut))
			return;

		g_Sio2FifoIn.pop_front();
		port = port & 1;

		switch (sioMode)
		{
			case SioMode::PAD:
				this->Pad();
				break;
			case SioMode::MULTITAP:
				this->Multitap();
				break;
			case SioMode::INFRARED:
				this->Infrared();
				break;
			case SioMode::IMODE:
				this->IMode();
				break;
			case SioMode::MEMCARD:
				if (this->port == 1 && ShouldLogPython1Sio2Port2())
				{
					const u8 commandByte = g_Sio2FifoIn.empty() ? 0xff : g_Sio2FifoIn.front();
					const u8 b0 = g_Sio2FifoIn.size() > 0 ? g_Sio2FifoIn[0] : 0xff;
					const u8 b1 = g_Sio2FifoIn.size() > 1 ? g_Sio2FifoIn[1] : 0xff;
					const u8 b2 = g_Sio2FifoIn.size() > 2 ? g_Sio2FifoIn[2] : 0xff;
					const u8 b3 = g_Sio2FifoIn.size() > 3 ? g_Sio2FifoIn[3] : 0xff;
					const u8 b4 = g_Sio2FifoIn.size() > 4 ? g_Sio2FifoIn[4] : 0xff;
					const u8 b5 = g_Sio2FifoIn.size() > 5 ? g_Sio2FifoIn[5] : 0xff;
					const u8 b6 = g_Sio2FifoIn.size() > 6 ? g_Sio2FifoIn[6] : 0xff;
					const u8 b7 = g_Sio2FifoIn.size() > 7 ? g_Sio2FifoIn[7] : 0xff;
					DevCon.WriteLn("Python1 SIO2: port2 memcard packet qpos=%u len=%u dma=%u cmd=0x%02x p1io_latch=0x%02x memcard_slot=%u bytes=%02x %02x %02x %02x %02x %02x %02x %02x",
						g_Sio2.queuePosition - 1, g_Sio2.commandLength, g_Sio2.dmaBlockSize,
						commandByte, FireWire::Devices::GetKonamiPython1P1IOLatchByte(),
						FireWire::Devices::GetKonamiPython1P1IOMemcardSlot(), b0, b1, b2, b3, b4, b5, b6, b7);
				}
				this->Memcard();
				break;
			default:
				Console.Error("%s(%02X) Unhandled SIO mode %02X", __FUNCTION__, data, sioMode);
				g_Sio2FifoOut.push_back(0xff);
				SetCmdStat(CmdStat::DISCONNECTED);
				break;
		}

		// If command was sent over SIO2 DMA, align g_Sio2FifoOut to the block size
		if (g_Sio2.dmaBlockSize > 0)
		{
			const size_t dmaDiff = g_Sio2FifoOut.size() % g_Sio2.dmaBlockSize;

			if (dmaDiff > 0)
			{
				const size_t padding = g_Sio2.dmaBlockSize - dmaDiff;

				for (size_t i = 0; i < padding; i++)
				{
					g_Sio2FifoOut.push_back(0x00);
				}
			}
		}
	}
}

u8 Sio2::Read()
{
	u8 ret = 0xff;

	if (!g_Sio2FifoOut.empty())
	{
		ret = g_Sio2FifoOut.front();
		g_Sio2FifoOut.pop_front();
	}
	else
	{
		Console.Warning("%s() g_Sio2FifoOut underflow! Returning 0xff.", __FUNCTION__);
	}

	Sio2Log.WriteLn("%s() SIO2 DATA Read (%02X)", __FUNCTION__, ret);
	return ret;
}

bool Sio2::DoState(StateWrapper& sw)
{
	if (!sw.DoMarker("Sio2"))
		return false;

	sw.Do(&CmdQueue);
	sw.Do(&PortCtrl0);
	sw.Do(&PortCtrl1);
	sw.Do(&dataIn);
	sw.Do(&dataOut);
	sw.Do(&ctrl);
	sw.Do(&CmdStat);
	sw.Do(&PortStat);
	sw.Do(&FifoStat);
	sw.Do(&FifoTxPos);
	sw.Do(&FifoRxPos);
	sw.Do(&iStat);
	sw.Do(&port);
	sw.Do(&queueRead);
	sw.Do(&queuePosition);
	sw.Do(&commandLength);
	sw.Do(&processedLength);
	sw.Do(&dmaBlockSize);
	sw.Do(&queueComplete);

	sw.Do(&g_Sio2FifoIn);
	sw.Do(&g_Sio2FifoOut);

	// CRCs for memory cards.
	// If the memory card hasn't changed when loading state, we can safely skip ejecting it.
	u64 mcdCrcs[SIO::PORTS][SIO::SLOTS];
	if (sw.IsWriting())
	{
		for (u32 port = 0; port < SIO::PORTS; port++)
		{
			for (u32 slot = 0; slot < SIO::SLOTS; slot++)
				mcdCrcs[port][slot] = mcds[port][slot].GetChecksum();
		}
	}
	sw.DoBytes(mcdCrcs, sizeof(mcdCrcs));

	if (sw.IsReading())
	{
		GameStudio::AbortTransfer();

		bool ejected = false;
		for (u32 port = 0; port < SIO::PORTS && !ejected; port++)
		{
			for (u32 slot = 0; slot < SIO::SLOTS; slot++)
			{
				if (mcdCrcs[port][slot] != mcds[port][slot].GetChecksum())
				{
					AutoEject::SetAll();
					ejected = true;
					break;
				}
			}
		}
	}

	sw.Do(&sioLastFrameMcdBusy);
	return sw.IsGood();
}
