// SPDX-FileCopyrightText: 2002-2026 PCSX2 Dev Team
// SPDX-License-Identifier: GPL-3.0+

#include "SIO/IMode/IModeHttp.h"
#include "SIO/IMode/IModeRedirect.h"

#include "common/Console.h"
#include "common/HTTPDownloader.h"
#include "common/ProgressCallback.h"
#include "common/StringUtil.h"

#include "fmt/format.h"

static constexpr std::string_view LINE_END = "\r\n";
static constexpr std::string_view HEADER_END = "\r\n\r\n";
static constexpr size_t MAX_REQUEST_SIZE = 256 * 1024;

// Below the 60 seconds after which the driver gives up.
static constexpr float TIMEOUT_IN_SECONDS = 30.0f;

namespace
{
	class CancelCallback final : public BaseProgressCallback
	{
	public:
		void Cancel() { m_cancelled = true; }

		void SetTitle(const char* title) override {}
		void DisplayError(const char* message) override {}
		void DisplayWarning(const char* message) override {}
		void DisplayInformation(const char* message) override {}
		void DisplayDebugMessage(const char* message) override {}
		void ModalError(const char* message) override {}
		bool ModalConfirmation(const char* message) override { return false; }
		void ModalInformation(const char* message) override {}
	};
} // namespace

struct IMode::HttpGateway::Transfer
{
	CancelCallback progress;
	std::unique_ptr<HTTPDownloader> downloader;

	~Transfer()
	{
		// The downloader does not free unfinished requests. This returns after one poll, as they are cancelled.
		progress.Cancel();
		if (downloader)
			downloader->WaitForAllRequests();
	}
};

std::optional<IMode::HttpRequest> IMode::HttpRequest::Parse(std::span<const u8> data)
{
	const std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
	const size_t header_end = text.find(HEADER_END);
	if (header_end == std::string_view::npos)
		return (data.size() > MAX_REQUEST_SIZE) ? std::optional<HttpRequest>(HttpRequest()) : std::nullopt;

	HttpRequest request;
	const std::string_view header = text.substr(0, header_end);
	const std::string_view request_line = header.substr(0, header.find(LINE_END));
	const size_t url_start = request_line.find(' ');
	const size_t url_end = request_line.rfind(' ');
	if (url_start == std::string_view::npos || url_end <= url_start)
		return HttpRequest();
	request.url = StringUtil::StripWhitespace(request_line.substr(url_start, url_end - url_start));

	size_t content_length = 0;
	for (size_t pos = header.find(LINE_END); pos != std::string_view::npos;)
	{
		pos += LINE_END.size();
		const size_t end = header.find(LINE_END, pos);
		const std::string_view line = header.substr(pos, (end == std::string_view::npos) ? end : (end - pos));
		pos = end;

		const size_t colon = line.find(':');
		if (colon == std::string_view::npos)
			continue;
		const std::string name(StringUtil::StripWhitespace(line.substr(0, colon)));
		const std::string_view value = StringUtil::StripWhitespace(line.substr(colon + 1));
		if (StringUtil::Strcasecmp(name.c_str(), "Content-Length") == 0)
			content_length = StringUtil::FromChars<u32>(value).value_or(0);
		else if (StringUtil::Strcasecmp(name.c_str(), "User-Agent") == 0)
			request.user_agent = value;
	}

	if (content_length > MAX_REQUEST_SIZE)
		return HttpRequest();

	const std::string_view body = text.substr(header_end + HEADER_END.size());
	if (body.size() < content_length)
		return std::nullopt;

	request.body = body.substr(0, content_length);
	request.method = request_line.substr(0, url_start);
	return request;
}

IMode::HttpGateway::HttpGateway() = default;
IMode::HttpGateway::~HttpGateway() = default;

void IMode::HttpGateway::Reset()
{
	m_transfer.reset();
	m_request.clear();
	m_response.reset();
	m_started = false;
}

void IMode::HttpGateway::Receive(std::span<const u8> data)
{
	if (m_started)
		return;

	m_request.insert(m_request.end(), data.begin(), data.end());
	std::optional<HttpRequest> request = HttpRequest::Parse(m_request);
	if (!request.has_value())
		return;

	m_started = true;
	Start(std::move(request.value()));
}

void IMode::HttpGateway::Start(HttpRequest request)
{
	const bool is_post = (request.method == "POST");
	if (!is_post && request.method != "GET")
	{
		Console.Error("i-mode: Unsupported or malformed HTTP request.");
		m_response.emplace();
		return;
	}

	const std::string url = RedirectTable::Load().Apply(request.url);
	if (url.empty())
	{
		Console.Error(fmt::format("i-mode: Can't redirect the URL '{}'.", request.url));
		m_response.emplace();
		return;
	}

	Console.WriteLn(fmt::format("i-mode: {} {} -> {}", request.method, request.url, url));

	m_transfer = std::make_unique<Transfer>();
	m_transfer->downloader = HTTPDownloader::Create(std::move(request.user_agent));
	if (!m_transfer->downloader)
	{
		m_transfer.reset();
		m_response.emplace();
		return;
	}

	m_transfer->downloader->SetTimeout(TIMEOUT_IN_SECONDS);

	auto callback = [this](s32 status_code, const std::string& content_type, HTTPDownloader::Request::Data data) {
		if (status_code == HTTPDownloader::HTTP_STATUS_CANCELLED)
			return;

		Console.WriteLn(fmt::format("i-mode: Server replied with status {}, {} bytes.", status_code, data.size()));
		if (status_code <= 0)
		{
			// Games may not expect an error page here. Uchuujin tte Naani? crashes if the page is short.
			Console.Error("i-mode: Can't reach the server.");
			m_response.emplace();
			return;
		}
		m_response = BuildResponse(status_code, content_type, data);
	};

	if (is_post)
	{
		m_transfer->downloader->CreatePostRequest(
			url, std::move(request.body), std::move(callback), &m_transfer->progress);
	}
	else
	{
		m_transfer->downloader->CreateRequest(url, std::move(callback), &m_transfer->progress);
	}
}

std::optional<std::vector<u8>> IMode::HttpGateway::Poll()
{
	if (m_transfer)
	{
		m_transfer->downloader->PollRequests();
		if (m_response.has_value())
			m_transfer.reset();
	}

	std::optional<std::vector<u8>> response;
	response.swap(m_response);
	return response;
}

std::vector<u8> IMode::HttpGateway::BuildResponse(
	int status_code, const std::string_view content_type, std::span<const u8> body)
{
	const char* reason = "Error";
	switch (status_code)
	{
		case 200:
			reason = "OK";
			break;
		case 400:
			reason = "Bad Request";
			break;
		case 404:
			reason = "Not Found";
			break;
		case 500:
			reason = "Internal Server Error";
			break;
		case 502:
			reason = "Bad Gateway";
			break;
		case 504:
			reason = "Gateway Timeout";
			break;
	}

	std::string header = fmt::format("HTTP/1.0 {} {}\r\n", status_code, reason);
	if (!content_type.empty())
		header += fmt::format("Content-Type: {}\r\n", content_type);
	header += fmt::format("Content-Length: {}\r\n\r\n", body.size());

	std::vector<u8> response(header.begin(), header.end());
	response.insert(response.end(), body.begin(), body.end());
	return response;
}
