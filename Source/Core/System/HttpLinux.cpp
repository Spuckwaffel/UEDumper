#include "Core/Base/Platform.hpp"

#if UEDUMPER_LINUX

#include "Core/System/Http.hpp"

#include <curl/curl.h>

#include <memory>

namespace
{
	constexpr long connectTimeoutSeconds = 30;
	constexpr long stalledTimeoutSeconds = 30;

	size_t AppendResponse(char* data, const size_t size, const size_t count, void* response)
	{
		static_cast<std::string*>(response)->append(data, size * count);

		return size * count;
	}
}

std::expected<Http::Response, std::string> Http::Send(const std::string_view method, const std::string& url, const std::string& body, const std::string& contentType)
{
	const std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
	if (!curl)
		return std::unexpected("curl couldn't be initialized");

	curl_slist* headerList = curl_slist_append(nullptr, "Expect:");

	if (!contentType.empty())
		headerList = curl_slist_append(headerList, ("Content-Type: " + contentType).c_str());

	const std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(headerList, curl_slist_free_all);

	Response response;

	curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, connectTimeoutSeconds);
	curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, stalledTimeoutSeconds);
	curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "UEDumper");
	curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
	curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, AppendResponse);
	curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &response.body);

	const std::string methodName(method);

	if (methodName != "GET")
	{
		curl_easy_setopt(curl.get(), CURLOPT_CUSTOMREQUEST, methodName.c_str());
		curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.data());
		curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
	}

	const auto result = curl_easy_perform(curl.get());
	if (result != CURLE_OK)
		return std::unexpected("Requesting " + url + " failed: " + curl_easy_strerror(result));

	long statusCode = 0;
	curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &statusCode);

	response.status = static_cast<int>(statusCode);

	return response;
}

#endif
