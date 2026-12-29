#include "Core/System/Http.hpp"

namespace
{
	constexpr int httpOk = 200;
}

std::expected<std::string, std::string> Http::Get(const std::string& url)
{
	auto response = Send("GET", url);
	if (!response)
		return std::unexpected(response.error());

	if (response->status != httpOk)
		return std::unexpected("Downloading " + url + " failed with HTTP status " + std::to_string(response->status));

	return std::move(response->body);
}
