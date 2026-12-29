#include "SDK.h"

#include "Scripts/Players.hpp"

#include <fstream>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace
{
	void LogPlayer(std::ofstream& log)
	{
		auto* world = ScriptRuntime::GetWorld();
		if (!world)
			return;

		auto* character = UGameplayStatics::GetPlayerCharacter(world, 0);
		if (!character)
		{
			log << "No player character" << std::endl;
			return;
		}

		const auto location = character->K2_GetActorLocation();

		log << character->GetPathName() << " at " << location.X << ", " << location.Y << ", " << location.Z << std::endl;
	}

	DWORD WINAPI Run(LPVOID module)
	{
		std::ofstream log("SDKExample.log");
		log << "F5 lists the players, F6 calls game functions, End unloads" << std::endl;

		while (!(GetAsyncKeyState(VK_END) & 1))
		{
			if (GetAsyncKeyState(VK_F5) & 1)
			{
				Scripts::Players::Run(log);
				log.flush();
			}

			if (GetAsyncKeyState(VK_F6) & 1)
				LogPlayer(log);

			Sleep(50);
		}

		log.close();
		FreeLibraryAndExitThread(static_cast<HMODULE>(module), 0);
	}
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason != DLL_PROCESS_ATTACH)
		return TRUE;

	DisableThreadLibraryCalls(instance);

	if (const auto thread = CreateThread(nullptr, 0, Run, instance, 0, nullptr))
		CloseHandle(thread);

	return TRUE;
}
