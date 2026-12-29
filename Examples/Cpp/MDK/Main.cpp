#include "GameInfo.hpp"
#include "MDKImports.h"
#include "Scripts/Players.hpp"

#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>

int main(int argumentCount, char** arguments)
{
	const char* processName = argumentCount > 1 ? arguments[1] : GameInfo::processName;

	const auto attached = Memory::Attach(processName);

	if (!attached)
	{
		std::fprintf(stderr, "Couldn't attach to %s: %s\n", processName, Memory::Describe(attached.error()));
		return 1;
	}

	if (!MDKRuntime::Initialize())
	{
		std::fputs("GObjects and GNames couldn't be read\n", stderr);
		Memory::Detach();
		return 1;
	}

	std::printf("Attached to %s, %d objects\n", Memory::ProcessName().c_str(), MDKRuntime::ObjectCount());

	while (true)
	{
		std::cout << "\nPlayers:\n";
		Scripts::Players::Run(std::cout);

		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
}
