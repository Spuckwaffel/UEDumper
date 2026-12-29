#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Backend.hpp"
#include "Protocol.hpp"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>

using SocketHandle = SOCKET;
constexpr SocketHandle InvalidSocket = INVALID_SOCKET;

static void closeSocket(SocketHandle socketHandle)
{
	closesocket(socketHandle);
}
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

using SocketHandle = int;
constexpr SocketHandle InvalidSocket = -1;

static void closeSocket(SocketHandle socketHandle)
{
	close(socketHandle);
}
#endif

constexpr std::uint32_t MaxRequestSize = 64 * 1024 * 1024;

static bool receiveExact(SocketHandle socketHandle, std::uint8_t* destination, std::size_t count)
{
	std::size_t received = 0;
	while (received < count)
	{
		const int chunk = recv(socketHandle, reinterpret_cast<char*>(destination + received), static_cast<int>(count - received), 0);
		if (chunk <= 0)
			return false;
		received += static_cast<std::size_t>(chunk);
	}
	return true;
}

static bool sendExact(SocketHandle socketHandle, const std::uint8_t* source, std::size_t count)
{
	std::size_t sent = 0;
	while (sent < count)
	{
		const std::size_t chunkLimit = std::min<std::size_t>(count - sent, 1 << 30);
		const int chunk = send(socketHandle, reinterpret_cast<const char*>(source + sent), static_cast<int>(chunkLimit), 0);
		if (chunk <= 0)
			return false;
		sent += static_cast<std::size_t>(chunk);
	}
	return true;
}

static bool sendResponse(SocketHandle socketHandle, const std::vector<std::uint8_t>& response)
{
	const std::uint32_t length = static_cast<std::uint32_t>(response.size());
	const std::uint8_t header[4] = { static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(length >> 8), static_cast<std::uint8_t>(length >> 16), static_cast<std::uint8_t>(length >> 24) };
	return sendExact(socketHandle, header, sizeof(header)) && sendExact(socketHandle, response.data(), response.size());
}

static void serveClient(SocketHandle clientSocket)
{
	Backend backend;
	std::vector<std::uint8_t> request;

	while (true)
	{
		std::uint8_t header[4] = {};
		if (!receiveExact(clientSocket, header, sizeof(header)))
			return;

		const std::uint32_t length = header[0] | (header[1] << 8) | (header[2] << 16) | (static_cast<std::uint32_t>(header[3]) << 24);
		if (length > MaxRequestSize)
		{
			sendResponse(clientSocket, { static_cast<std::uint8_t>(Status::Failed) });
			return;
		}

		request.resize(length);
		if (!receiveExact(clientSocket, request.data(), length))
			return;

		if (!sendResponse(clientSocket, handleRequest(backend, request)))
			return;
	}
}

int main(int argumentCount, char** arguments)
{
	const std::span<char* const> allArguments(arguments, static_cast<std::size_t>(argumentCount));
	const auto separator = std::ranges::find(allArguments, std::string_view("--"), [](const char* argument)
	                                         { return std::string_view(argument); });

	std::span<char* const> backendOptions;
	if (separator != allArguments.end())
		backendOptions = { separator + 1, allArguments.end() };

	argumentCount = static_cast<int>(separator - allArguments.begin());

	std::string host = "127.0.0.1";
	int port = 7878;

	if (argumentCount >= 3)
	{
		host = arguments[1];
		port = std::atoi(arguments[2]);
	}
	else if (argumentCount == 2)
	{
		const std::string address = arguments[1];
		const std::size_t colon = address.rfind(':');
		if (colon == std::string::npos)
			port = std::atoi(address.c_str());
		else
		{
			host = address.substr(0, colon);
			port = std::atoi(address.c_str() + colon + 1);
		}
	}

	if (port <= 0 || port > 65535)
	{
		std::fprintf(stderr, "usage: %s [host] [port] | [host:port] | [port] [-- provider options]\n", arguments[0]);
		return 1;
	}

#ifdef _WIN32
	WSADATA winsockData;
	if (WSAStartup(MAKEWORD(2, 2), &winsockData) != 0)
		return 1;
#else
	signal(SIGPIPE, SIG_IGN);
#endif

	const SocketHandle listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
	if (listenSocket == InvalidSocket)
		return 1;

	const int reuseAddress = 1;
	setsockopt(listenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuseAddress), sizeof(reuseAddress));

	sockaddr_in listenAddress = {};
	listenAddress.sin_family = AF_INET;
	listenAddress.sin_port = htons(static_cast<std::uint16_t>(port));
	if (inet_pton(AF_INET, host.c_str(), &listenAddress.sin_addr) != 1)
	{
		std::fprintf(stderr, "invalid IPv4 address: %s\n", host.c_str());
		return 1;
	}

	if (bind(listenSocket, reinterpret_cast<sockaddr*>(&listenAddress), sizeof(listenAddress)) != 0 || listen(listenSocket, 1) != 0)
	{
		std::fprintf(stderr, "cannot listen on %s:%d\n", host.c_str(), port);
		return 1;
	}

	if (!Backend::initialize(backendOptions))
		return 1;

	std::printf("Memory provider listening on %s:%d\n", host.c_str(), port);
	std::fflush(stdout);

	while (true)
	{
		const SocketHandle clientSocket = accept(listenSocket, nullptr, nullptr);
		if (clientSocket == InvalidSocket)
			continue;

		const int noDelay = 1;
		setsockopt(clientSocket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

		serveClient(clientSocket);
		closeSocket(clientSocket);
	}
}
