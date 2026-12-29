#pragma once

#include <expected>
#include <string>
#include <string_view>

namespace Http
{
	struct Response
	{
		int status = 0;
		std::string body;
	};

	[[nodiscard]] std::expected<Response, std::string> Send(std::string_view method, const std::string& url, const std::string& body = {}, const std::string& contentType = {});

	[[nodiscard]] std::expected<std::string, std::string> Get(const std::string& url);
}
