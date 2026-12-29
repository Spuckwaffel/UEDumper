#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

struct McpToolResult
{
	std::string text;
	bool isError = false;
};

struct McpTool
{
	std::string name;
	std::string description;
	nlohmann::json inputSchema;
	std::function<McpToolResult(const nlohmann::json& arguments)> handler;
};

class McpServer
{
public:
	McpServer();

	McpServer(const McpServer&) = delete;

	McpServer& operator=(const McpServer&) = delete;

	~McpServer();

	void AddTool(McpTool tool);

	void SetWakeCallback(std::function<void()> callback);

	bool Start(uint16_t port);

	void Stop();

	void Close();

	bool IsRunning() const;

	uint16_t Port() const;

	void Poll();

	void RunToolsInBackground();

	void RunWhenPolled(std::function<void()> work);

	std::string RunningTool() const;

	uint64_t StartedCalls() const;

private:
	struct Implementation;

	std::unique_ptr<Implementation> implementation;
};
