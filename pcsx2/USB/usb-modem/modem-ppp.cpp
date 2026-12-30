// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "USB/usb-modem/modem-line.h"

#include "DEV9/DEV9.h"
#include "DEV9/sockets.h"

#include "common/Console.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <span>

// PPP server (RFC 1661, 1662, 1332, 1877, 1334, 1994) for a modem line.
// Every user name and password is accepted.

namespace usb_modem
{
	namespace
	{
		using Clock = std::chrono::steady_clock;

		enum Protocol : u16
		{
			PROTO_IP = 0x0021,
			PROTO_IPCP = 0x8021,
			PROTO_LCP = 0xc021,
			PROTO_PAP = 0xc023,
			PROTO_CHAP = 0xc223,
		};

		enum Code : u8
		{
			CONF_REQ = 1,
			CONF_ACK = 2,
			CONF_NAK = 3,
			CONF_REJ = 4,
			TERM_REQ = 5,
			TERM_ACK = 6,
			CODE_REJ = 7,
			PROTO_REJ = 8,
			ECHO_REQ = 9,
			ECHO_REPLY = 10,
			DISCARD_REQ = 11,
		};

		enum LcpOption : u8
		{
			LCP_MRU = 1,
			LCP_ACCM = 2,
			LCP_AUTH = 3,
			LCP_MAGIC = 5,
			LCP_PFC = 7,
			LCP_ACFC = 8,
		};

		enum IpcpOption : u8
		{
			IPCP_ADDRESS = 3,
			IPCP_DNS1 = 129,
			IPCP_DNS2 = 131,
		};

		constexpr u8 FLAG = 0x7e;
		constexpr u8 ESCAPE = 0x7d;
		constexpr u8 ESCAPE_XOR = 0x20;
		constexpr u16 FCS_GOOD = 0xf0b8;
		constexpr size_t MAX_FRAME_SIZE = 1600;
		constexpr size_t ETHERNET_HEADER_SIZE = 14;
		constexpr size_t IP_HEADER_SIZE = 20;

		constexpr u32 MAGIC = 0x50435832;
		// The socket adapter gives this address to the console, its own address is also the DNS server.
		constexpr u8 CLIENT_HOST = 100;

		constexpr auto FIRST_REQUEST_DELAY = std::chrono::milliseconds(1000);
		constexpr auto REQUEST_INTERVAL = std::chrono::milliseconds(3000);
		constexpr u32 MAX_REQUESTS = 20;

		constexpr std::array<u16, 256> FCS_TABLE = []() {
			std::array<u16, 256> table = {};
			for (u32 i = 0; i < 256; i++)
			{
				u16 value = static_cast<u16>(i);
				for (int bit = 0; bit < 8; bit++)
					value = (value & 1) ? static_cast<u16>((value >> 1) ^ 0x8408) : static_cast<u16>(value >> 1);
				table[i] = value;
			}
			return table;
		}();

		u16 GetFcs(std::span<const u8> data)
		{
			u16 fcs = 0xffff;
			for (const u8 byte : data)
				fcs = static_cast<u16>((fcs >> 8) ^ FCS_TABLE[(fcs ^ byte) & 0xff]);
			return fcs;
		}

		u16 ReadU16(const u8* data)
		{
			return static_cast<u16>((data[0] << 8) | data[1]);
		}

		u32 ReadU32(const u8* data)
		{
			return (static_cast<u32>(ReadU16(data)) << 16) | ReadU16(data + 2);
		}

		void PutU32(std::vector<u8>& out, u32 value)
		{
			for (int shift = 24; shift >= 0; shift -= 8)
				out.push_back(static_cast<u8>(value >> shift));
		}

		class PppSession final : public Line
		{
		public:
			explicit PppSession(SocketAdapter* adapter);
			~PppSession() override;

			void Poll() override;
			Status GetStatus() const override;
			bool CanWrite() const override { return true; }
			void Write(const u8* data, size_t size) override;
			void Read(std::vector<u8>& data, size_t max_size) override;

		private:
			// State of LCP or IPCP
			struct Control
			{
				Protocol protocol;
				bool active = false;
				bool ack_sent = false;
				bool ack_received = false;
				u8 id = 0;
				u32 requests = 0;
				Clock::time_point next_request{};

				bool IsOpen() const { return ack_sent && ack_received; }
			};

			enum class Auth
			{
				None,
				Pap,
				Chap,
			};

			void HandleFrame();
			void HandleControl(Control& control, std::span<const u8> packet);
			void HandleRequest(Control& control, u8 id, std::span<const u8> options);
			void HandleRefusal(Control& control, bool rejected, std::span<const u8> options);
			void HandlePap(std::span<const u8> packet);
			void HandleChap(std::span<const u8> packet);
			void HandleIp(std::span<const u8> packet);

			void ActivateControl(Control& control, Clock::duration delay);
			void ControlChanged(Control& control);
			void SendRequest(Control& control);
			void SendChapChallenge();
			void Authenticated();
			void SendPacket(Protocol protocol, u8 code, u8 id, std::span<const u8> data);
			void SendFrame(Protocol protocol, std::span<const u8> data);

			SocketAdapter* m_adapter;
			bool m_closed = false;

			Control m_lcp{PROTO_LCP};
			Control m_ipcp{PROTO_IPCP};
			Auth m_auth = Auth::Pap;
			bool m_authenticated = false;
			u8 m_chap_id = 0;
			Clock::time_point m_next_challenge{};

			// Options which we request, cleared when the client rejects them
			bool m_request_accm = true;
			bool m_request_magic = true;
			bool m_request_compression = true;
			bool m_request_address = true;

			u32 m_tx_accm = 0xffffffff;
			PacketReader::IP::IP_Address m_client_ip;

			std::vector<u8> m_rx_frame;
			bool m_rx_escape = false;
			bool m_rx_overflow = false;

			std::vector<u8> m_tx;
		};

		class PppServerImpl final : public PppServer
		{
		public:
			std::unique_ptr<Line> Connect() override
			{
				if (!m_adapter)
				{
					// The constructor writes its MAC address to the EEPROM of the network adapter, which may be in use.
					std::array<u16, 4> eeprom = {};
					if (dev9.eeprom)
						std::copy_n(dev9.eeprom, eeprom.size(), eeprom.begin());

					// Names of devices are different for the other APIs.
					const bool use_device = EmuConfig.DEV9.EthApi == Pcsx2Config::DEV9Options::NetApi::Sockets && !EmuConfig.DEV9.EthDevice.empty();
					m_adapter = std::make_unique<SocketAdapter>(use_device ? EmuConfig.DEV9.EthDevice : std::string("Auto"));

					if (dev9.eeprom)
						std::copy_n(eeprom.begin(), eeprom.size(), dev9.eeprom);
				}
				else if (m_adapter->isInitialised())
				{
					m_adapter->reloadSettings();
				}

				if (!m_adapter->isInitialised())
				{
					Console.Error("Modem: The host has no network connection.");
					m_adapter.reset();
					return nullptr;
				}

				return std::make_unique<PppSession>(m_adapter.get());
			}

		private:
			// Kept between the calls because destroying it waits for the DNS requests.
			std::unique_ptr<SocketAdapter> m_adapter;
		};

		PppSession::PppSession(SocketAdapter* adapter)
			: m_adapter(adapter)
			, m_client_ip(NetAdapter::internalIP)
		{
			m_client_ip.bytes[3] = CLIENT_HOST;
			// Clients can have a login script which waits for a prompt, so they get some time to start by themselves.
			ActivateControl(m_lcp, FIRST_REQUEST_DELAY);
		}

		PppSession::~PppSession()
		{
			m_adapter->reset();
		}

		Line::Status PppSession::GetStatus() const
		{
			return (m_closed && m_tx.empty()) ? Status::Closed : Status::Connected;
		}

		void PppSession::Poll()
		{
			if (m_closed)
				return;

			const Clock::time_point now = Clock::now();
			for (Control* control : {&m_lcp, &m_ipcp})
			{
				if (!control->active || control->ack_received || now < control->next_request)
					continue;

				if (control->requests >= MAX_REQUESTS)
				{
					Console.Warning("Modem: PPP: The client doesn't answer, hanging up.");
					m_closed = true;
					return;
				}
				SendRequest(*control);
			}

			if (m_lcp.IsOpen() && !m_authenticated && m_auth == Auth::Chap && now >= m_next_challenge)
				SendChapChallenge();
		}

		void PppSession::Write(const u8* data, size_t size)
		{
			for (size_t i = 0; i < size && !m_closed; i++)
			{
				const u8 byte = data[i];
				if (byte == FLAG)
				{
					// An escape directly before the flag aborts the frame.
					if (!m_rx_escape && !m_rx_overflow)
						HandleFrame();
					m_rx_frame.clear();
					m_rx_escape = false;
					m_rx_overflow = false;
				}
				else if (byte == ESCAPE)
				{
					m_rx_escape = true;
				}
				else if (m_rx_frame.size() >= MAX_FRAME_SIZE)
				{
					m_rx_overflow = true;
				}
				else
				{
					m_rx_frame.push_back(m_rx_escape ? (byte ^ ESCAPE_XOR) : byte);
					m_rx_escape = false;
				}
			}
		}

		void PppSession::Read(std::vector<u8>& data, size_t max_size)
		{
			if (!m_closed && m_ipcp.IsOpen())
			{
				NetPacket packet;
				while (m_tx.size() < max_size && m_adapter->recv(&packet))
				{
					if (packet.size < static_cast<int>(ETHERNET_HEADER_SIZE + IP_HEADER_SIZE))
						continue;
					const u8* ip = reinterpret_cast<const u8*>(packet.buffer) + ETHERNET_HEADER_SIZE;
					SendFrame(PROTO_IP, {ip, packet.size - ETHERNET_HEADER_SIZE});
				}
			}

			const size_t size = std::min(m_tx.size(), max_size);
			data.insert(data.end(), m_tx.begin(), m_tx.begin() + size);
			m_tx.erase(m_tx.begin(), m_tx.begin() + size);
		}

		void PppSession::HandleFrame()
		{
			// The shortest frame has one byte of protocol and two of FCS. Text of a login script ends up here as well.
			if (m_rx_frame.size() < 4)
				return;
			if (GetFcs(m_rx_frame) != FCS_GOOD)
			{
				DevCon.Warning("Modem: PPP: Frame of %zu bytes with a wrong checksum.", m_rx_frame.size());
				return;
			}

			std::span<const u8> frame(m_rx_frame.data(), m_rx_frame.size() - 2);
			if (frame.size() >= 2 && frame[0] == 0xff && frame[1] == 0x03)
				frame = frame.subspan(2);
			if (frame.empty())
				return;

			u16 protocol = frame[0];
			size_t header_size = 1;
			if (!(protocol & 1))
			{
				if (frame.size() < 2)
					return;
				protocol = ReadU16(frame.data());
				header_size = 2;
			}
			const std::span<const u8> packet = frame.subspan(header_size);

			switch (protocol)
			{
				case PROTO_LCP:
					HandleControl(m_lcp, packet);
					break;
				case PROTO_PAP:
					HandlePap(packet);
					break;
				case PROTO_CHAP:
					HandleChap(packet);
					break;
				case PROTO_IPCP:
					// The client sends it again if the authentication isn't finished yet.
					if (m_authenticated)
						HandleControl(m_ipcp, packet);
					break;
				case PROTO_IP:
					if (m_ipcp.IsOpen())
						HandleIp(packet);
					break;
				default:
				{
					if (!m_lcp.IsOpen())
						break;
					DevCon.WriteLn("Modem: PPP: Rejecting protocol %04x.", protocol);
					std::vector<u8> data = {static_cast<u8>(protocol >> 8), static_cast<u8>(protocol)};
					data.insert(data.end(), packet.begin(), packet.end());
					SendPacket(PROTO_LCP, PROTO_REJ, ++m_lcp.id, data);
					break;
				}
			}
		}

		void PppSession::ActivateControl(Control& control, Clock::duration delay)
		{
			control.active = true;
			control.ack_sent = false;
			control.ack_received = false;
			control.requests = 0;
			control.next_request = Clock::now() + delay;
		}

		void PppSession::HandleControl(Control& control, std::span<const u8> packet)
		{
			if (packet.size() < 4)
				return;
			const u8 code = packet[0];
			const u8 id = packet[1];
			const u16 length = ReadU16(&packet[2]);
			if (length < 4 || length > packet.size())
				return;
			const std::span<const u8> data = packet.subspan(4, length - 4);

			switch (code)
			{
				case CONF_REQ:
					HandleRequest(control, id, data);
					break;

				case CONF_ACK:
					if (id != control.id || control.ack_received)
						break;
					control.ack_received = true;
					ControlChanged(control);
					break;

				case CONF_NAK:
				case CONF_REJ:
					if (id != control.id || control.ack_received)
						break;
					HandleRefusal(control, code == CONF_REJ, data);
					SendRequest(control);
					break;

				case TERM_REQ:
					SendPacket(control.protocol, TERM_ACK, id, {});
					Console.WriteLn("Modem: PPP: The client closed the connection.");
					m_closed = true;
					break;

				case ECHO_REQ:
				{
					if (&control != &m_lcp || !control.IsOpen())
						break;
					std::vector<u8> reply;
					PutU32(reply, m_request_magic ? MAGIC : 0);
					if (data.size() > 4)
						reply.insert(reply.end(), data.begin() + 4, data.end());
					SendPacket(PROTO_LCP, ECHO_REPLY, id, reply);
					break;
				}

				case PROTO_REJ:
					if (data.size() >= 2 && ReadU16(data.data()) == PROTO_IPCP)
					{
						Console.Error("Modem: PPP: The client doesn't support IP.");
						m_closed = true;
					}
					break;

				case TERM_ACK:
				case CODE_REJ:
				case ECHO_REPLY:
				case DISCARD_REQ:
					break;

				default:
					SendPacket(control.protocol, CODE_REJ, ++control.id, packet.first(length));
					break;
			}
		}

		void PppSession::HandleRequest(Control& control, u8 id, std::span<const u8> options)
		{
			std::vector<u8> reject;
			std::vector<u8> nak;
			u32 accm = 0xffffffff;

			for (size_t pos = 0; pos < options.size();)
			{
				if (options.size() - pos < 2 || options[pos + 1] < 2 || options[pos + 1] > options.size() - pos)
					return;
				const u8 type = options[pos];
				const std::span<const u8> option = options.subspan(pos, options[pos + 1]);
				const std::span<const u8> value = option.subspan(2);
				pos += option.size();

				bool known = false;
				if (&control == &m_lcp)
				{
					known = (type == LCP_MRU && value.size() == 2) || (type == LCP_ACCM && value.size() == 4) ||
							(type == LCP_MAGIC && value.size() == 4) || ((type == LCP_PFC || type == LCP_ACFC) && value.empty());
					if (known && type == LCP_ACCM)
						accm = ReadU32(value.data());
				}
				else
				{
					known = (type == IPCP_ADDRESS || type == IPCP_DNS1 || type == IPCP_DNS2) && value.size() == 4;
					if (known)
					{
						// The client learns its address and the DNS server from the reply.
						const u8* wanted = (type == IPCP_ADDRESS) ? m_client_ip.bytes : NetAdapter::internalIP.bytes;
						if (std::memcmp(value.data(), wanted, 4) != 0)
						{
							nak.insert(nak.end(), {type, 6});
							nak.insert(nak.end(), wanted, wanted + 4);
						}
					}
				}

				if (!known)
					reject.insert(reject.end(), option.begin(), option.end());
			}

			// A request after the connection was established starts the negotiation again.
			if (control.IsOpen())
			{
				if (&control == &m_lcp)
				{
					m_authenticated = false;
					m_ipcp.active = m_ipcp.ack_sent = m_ipcp.ack_received = false;
					m_tx_accm = 0xffffffff;
				}
				ActivateControl(control, {});
			}
			else if (!control.active)
			{
				ActivateControl(control, {});
			}

			if (control.requests == 0)
				SendRequest(control);

			if (!reject.empty() || !nak.empty())
			{
				control.ack_sent = false;
				if (!reject.empty())
					SendPacket(control.protocol, CONF_REJ, id, reject);
				else
					SendPacket(control.protocol, CONF_NAK, id, nak);
				return;
			}

			if (&control == &m_lcp)
				m_tx_accm = accm;
			SendPacket(control.protocol, CONF_ACK, id, options);
			control.ack_sent = true;
			ControlChanged(control);
		}

		void PppSession::HandleRefusal(Control& control, bool rejected, std::span<const u8> options)
		{
			for (size_t pos = 0; pos + 2 <= options.size() && options[pos + 1] >= 2; pos += options[pos + 1])
			{
				const u8 type = options[pos];
				if (&control == &m_ipcp)
				{
					if (type == IPCP_ADDRESS)
						m_request_address = false;
					continue;
				}

				switch (type)
				{
					case LCP_AUTH:
						if (rejected)
							m_auth = Auth::None;
						else if (pos + 4 <= options.size() && ReadU16(&options[pos + 2]) == PROTO_CHAP)
							m_auth = Auth::Chap;
						else
							m_auth = Auth::None;
						break;
					case LCP_ACCM:
						// Everything is received correctly with any map.
						m_request_accm = false;
						break;
					case LCP_MAGIC:
						m_request_magic = false;
						break;
					case LCP_PFC:
					case LCP_ACFC:
						m_request_compression = false;
						break;
					default:
						break;
				}
			}
		}

		void PppSession::ControlChanged(Control& control)
		{
			if (!control.IsOpen())
				return;

			if (&control == &m_ipcp)
			{
				Console.WriteLn("Modem: PPP: Connected, the address of the console is %u.%u.%u.%u.",
					m_client_ip.bytes[0], m_client_ip.bytes[1], m_client_ip.bytes[2], m_client_ip.bytes[3]);
				return;
			}

			if (m_auth == Auth::None)
				Authenticated();
			else if (m_auth == Auth::Chap)
				SendChapChallenge();
		}

		void PppSession::SendRequest(Control& control)
		{
			std::vector<u8> options;
			if (&control == &m_lcp)
			{
				if (m_request_accm)
					options.insert(options.end(), {LCP_ACCM, 6, 0, 0, 0, 0});
				if (m_auth == Auth::Pap)
					options.insert(options.end(), {LCP_AUTH, 4, PROTO_PAP >> 8, PROTO_PAP & 0xff});
				else if (m_auth == Auth::Chap)
					options.insert(options.end(), {LCP_AUTH, 5, PROTO_CHAP >> 8, PROTO_CHAP & 0xff, 5}); // MD5
				if (m_request_magic)
				{
					options.insert(options.end(), {LCP_MAGIC, 6});
					PutU32(options, MAGIC);
				}
				if (m_request_compression)
					options.insert(options.end(), {LCP_PFC, 2, LCP_ACFC, 2});
			}
			else if (m_request_address)
			{
				const u8* ip = NetAdapter::internalIP.bytes;
				options.insert(options.end(), {IPCP_ADDRESS, 6, ip[0], ip[1], ip[2], ip[3]});
			}

			control.requests++;
			control.next_request = Clock::now() + REQUEST_INTERVAL;
			SendPacket(control.protocol, CONF_REQ, ++control.id, options);
		}

		void PppSession::HandlePap(std::span<const u8> packet)
		{
			// Authenticate-Request, repeated if our reply was lost
			if (packet.size() < 4 || packet[0] != 1 || !m_lcp.IsOpen())
				return;
			const u8 empty_message = 0;
			SendPacket(PROTO_PAP, 2, packet[1], {&empty_message, 1});
			Authenticated();
		}

		void PppSession::SendChapChallenge()
		{
			std::vector<u8> data = {16};
			for (u32 i = 0; i < 16; i++)
				data.push_back(static_cast<u8>(i * 37 + 11)); // The reply isn't checked.
			for (const char c : {'P', 'C', 'S', 'X', '2'})
				data.push_back(static_cast<u8>(c));
			m_next_challenge = Clock::now() + REQUEST_INTERVAL;
			SendPacket(PROTO_CHAP, 1, ++m_chap_id, data);
		}

		void PppSession::HandleChap(std::span<const u8> packet)
		{
			// Response
			if (packet.size() < 4 || packet[0] != 2 || !m_lcp.IsOpen())
				return;
			SendPacket(PROTO_CHAP, 3, packet[1], {});
			Authenticated();
		}

		void PppSession::Authenticated()
		{
			if (m_authenticated)
				return;
			m_authenticated = true;
			ActivateControl(m_ipcp, {});
			SendRequest(m_ipcp);
		}

		void PppSession::HandleIp(std::span<const u8> packet)
		{
			// The parsers of DEV9 trust the lengths.
			if (packet.size() < IP_HEADER_SIZE || (packet[0] >> 4) != 4)
				return;
			const size_t header_size = (packet[0] & 0xf) * 4;
			const size_t length = ReadU16(&packet[2]);
			const size_t min_payload = (packet[9] == 6) ? 20 : 8; // TCP, or UDP and ICMP
			if (header_size < IP_HEADER_SIZE || length > packet.size() || length < header_size + min_payload)
				return;

			NetPacket ethernet;
			if (ETHERNET_HEADER_SIZE + length > sizeof(ethernet.buffer))
				return;
			std::memset(ethernet.buffer, 0, 12);
			ethernet.buffer[12] = 0x08; // IPv4
			ethernet.buffer[13] = 0x00;
			std::memcpy(ethernet.buffer + ETHERNET_HEADER_SIZE, packet.data(), length);
			ethernet.size = static_cast<int>(ETHERNET_HEADER_SIZE + length);
			m_adapter->send(&ethernet);
		}

		void PppSession::SendPacket(Protocol protocol, u8 code, u8 id, std::span<const u8> data)
		{
			const size_t length = std::min<size_t>(4 + data.size(), 1500);
			std::vector<u8> packet = {code, id, static_cast<u8>(length >> 8), static_cast<u8>(length)};
			packet.insert(packet.end(), data.begin(), data.begin() + (length - 4));
			SendFrame(protocol, packet);
		}

		void PppSession::SendFrame(Protocol protocol, std::span<const u8> data)
		{
			std::vector<u8> frame = {0xff, 0x03, static_cast<u8>(protocol >> 8), static_cast<u8>(protocol)};
			frame.insert(frame.end(), data.begin(), data.end());
			const u16 fcs = static_cast<u16>(~GetFcs(frame));
			frame.push_back(static_cast<u8>(fcs));
			frame.push_back(static_cast<u8>(fcs >> 8));

			const u32 accm = (protocol == PROTO_LCP) ? 0xffffffff : m_tx_accm;
			m_tx.push_back(FLAG);
			for (const u8 byte : frame)
			{
				if (byte == FLAG || byte == ESCAPE || (byte < 0x20 && ((accm >> byte) & 1)))
				{
					m_tx.push_back(ESCAPE);
					m_tx.push_back(byte ^ ESCAPE_XOR);
				}
				else
				{
					m_tx.push_back(byte);
				}
			}
			m_tx.push_back(FLAG);
		}
	} // namespace

	std::unique_ptr<PppServer> PppServer::Create()
	{
		return std::make_unique<PppServerImpl>();
	}
} // namespace usb_modem
