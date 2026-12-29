#include "Core/Base/Platform.hpp"

#if UEDUMPER_WINDOWS

#include "Core/System/Http.hpp"

#include <windows.h>
#include <winhttp.h>

#include <memory>

namespace
{
	struct InternetHandleCloser
	{
		void operator()(HINTERNET handle) const { WinHttpCloseHandle(handle); }
	};

	using InternetHandle = std::unique_ptr<void, InternetHandleCloser>;

	std::unexpected<std::string> Failure(const std::string& url, const std::string& stage)
	{
		return std::unexpected("Requesting " + url + " failed while " + stage + " (error " + std::to_string(GetLastError()) + ")");
	}

	std::wstring Widen(const std::string_view text)
	{
		const auto wideLength = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);

		std::wstring wideText(static_cast<size_t>(wideLength), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), wideText.data(), wideLength);

		return wideText;
	}
}

std::expected<Http::Response, std::string> Http::Send(const std::string_view method, const std::string& url, const std::string& body, const std::string& contentType)
{
	const auto wideUrl = Widen(url);

	URL_COMPONENTS urlComponents{};
	urlComponents.dwStructSize = sizeof(urlComponents);
	urlComponents.dwHostNameLength = static_cast<DWORD>(-1);
	urlComponents.dwUrlPathLength = static_cast<DWORD>(-1);
	urlComponents.dwExtraInfoLength = static_cast<DWORD>(-1);

	if (!WinHttpCrackUrl(wideUrl.c_str(), 0, 0, &urlComponents))
		return Failure(url, "parsing the URL");

	const std::wstring hostName(urlComponents.lpszHostName, urlComponents.dwHostNameLength);
	const std::wstring requestPath(urlComponents.lpszUrlPath, urlComponents.dwUrlPathLength + urlComponents.dwExtraInfoLength);
	const DWORD requestFlags = urlComponents.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;

	const InternetHandle session(WinHttpOpen(L"UEDumper", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
	if (!session)
		return Failure(url, "opening a session");

	const InternetHandle connection(WinHttpConnect(session.get(), hostName.c_str(), urlComponents.nPort, 0));
	if (!connection)
		return Failure(url, "connecting");

	const auto wideMethod = Widen(method);

	const InternetHandle request(WinHttpOpenRequest(connection.get(), wideMethod.c_str(), requestPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, requestFlags));
	if (!request)
		return Failure(url, "opening the request");

	const auto headers = contentType.empty() ? std::wstring() : L"Content-Type: " + Widen(contentType) + L"\r\n";
	const auto bodySize = static_cast<DWORD>(body.size());

	const bool sent = WinHttpSendRequest(
		request.get(), headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), headers.empty() ? 0 : static_cast<DWORD>(-1L), body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()), bodySize, bodySize, 0);

	if (!sent)
		return Failure(url, "sending the request");

	if (!WinHttpReceiveResponse(request.get(), nullptr))
		return Failure(url, "receiving the response");

	DWORD statusCode = 0;
	DWORD statusCodeSize = sizeof(statusCode);

	if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &statusCodeSize, WINHTTP_NO_HEADER_INDEX))
		return Failure(url, "reading the status code");

	Response response;
	response.status = static_cast<int>(statusCode);

	while (true)
	{
		DWORD availableBytes = 0;
		if (!WinHttpQueryDataAvailable(request.get(), &availableBytes))
			return Failure(url, "reading the response");

		if (availableBytes == 0)
			break;

		const auto previousSize = response.body.size();
		response.body.resize(previousSize + availableBytes);

		DWORD readBytes = 0;
		if (!WinHttpReadData(request.get(), response.body.data() + previousSize, availableBytes, &readBytes))
			return Failure(url, "reading the response");

		response.body.resize(previousSize + readBytes);
	}

	return response;
}

#endif
