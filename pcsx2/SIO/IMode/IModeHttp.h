// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#pragma once

#include "common/Pcsx2Defs.h"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

class HTTPDownloader;

// The i-mode gateway: takes the HTTP request of the game from the transport layer, fetches the page from the
// replacement server and builds the response. Requests run asynchronously, the emulated machine never waits for them.
namespace IMode
{
	struct HttpRequest
	{
		std::string method;
		std::string url;
		std::string user_agent;
		std::string body;

		/// Parses a request. Returns nothing while it is incomplete. A malformed request has an empty method.
		static std::optional<HttpRequest> Parse(std::span<const u8> data);
	};

	class HttpGateway
	{
	public:
		HttpGateway();
		~HttpGateway();

		/// Drops the current request.
		void Reset();

		/// Adds request data. Starts the transfer as soon as the request is complete.
		void Receive(std::span<const u8> data);

		/// Whether the request is complete. More data is needed otherwise.
		bool IsStarted() const { return m_started; }

		/// Returns the response once, when it is available. It is empty if there is none, because the server can't be
		/// reached or the request is not usable.
		std::optional<std::vector<u8>> Poll();

		static std::vector<u8> BuildResponse(
			int status_code, const std::string_view content_type, std::span<const u8> body);

	private:
		struct Transfer;

		void Start(HttpRequest request);

		std::vector<u8> m_request;
		bool m_started = false;
		std::optional<std::vector<u8>> m_response;
		std::unique_ptr<Transfer> m_transfer;
	};
} // namespace IMode
