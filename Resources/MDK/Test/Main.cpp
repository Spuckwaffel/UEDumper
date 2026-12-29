#include "MDKImports.h"

#if __has_include("GameInfo.hpp")
#include "GameInfo.hpp"
#define MDK_HAS_GAME_INFO 1
#else
#define MDK_HAS_GAME_INFO 0
#define MDK_HAS_LEVEL_COLLECTION 0
#endif

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <string>
#include <string_view>
#include <thread>

namespace
{
	struct Options
	{
		std::string process;
		uint64_t gWorldRva = 0;
		std::string gWorldModule;
		uint64_t worldAddress = 0;
		int frames = 1;
		int intervalMilliseconds = 1000;
		int maximumActors = 10;
	};

	void PrintUsage()
	{
		std::puts("Usage: MDKTest [options]");
		std::puts("");
		std::puts("  --process <name|pid>  Process to attach to");
		std::puts("  --gworld <rva>        GWorld offset from its module, in hex");
		std::puts("  --gworld-module <name> Module the GWorld offset is relative to (default: the main module)");
		std::puts("  --world <address>     Read this UWorld address instead of GWorld, in hex");
		std::puts("                        Without either, the world is searched in GObjects");
		std::puts("  --frames <count>      Frames to read (default 1)");
		std::puts("  --interval <ms>       Delay between frames (default 1000)");
		std::puts("  --actors <count>      Actors to list per frame (default 10)");
		std::puts("  -h, --help            Show this help");
	}

	bool ParseNumber(std::string_view text, uint64_t& value, int base)
	{
		if (base == 16 && (text.starts_with("0x") || text.starts_with("0X")))
			text.remove_prefix(2);

		const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, base);

		return !text.empty() && error == std::errc() && end == text.data() + text.size();
	}

	bool ParseOptions(const int argumentCount, char** arguments, Options& options)
	{
#if MDK_HAS_GAME_INFO
		options.process = GameInfo::processName;
		options.gWorldRva = GameInfo::gWorldRva;
		options.gWorldModule = GameInfo::gWorldModule;
#endif

		for (int index = 1; index < argumentCount; index++)
		{
			const std::string_view argument = arguments[index];

			if (argument == "-h" || argument == "--help")
				return false;

			if (index + 1 >= argumentCount)
			{
				std::fprintf(stderr, "%s needs a value\n", arguments[index]);
				return false;
			}

			const std::string_view value = arguments[++index];
			uint64_t number = 0;

			if (argument == "--process")
				options.process = value;
			else if (argument == "--gworld" && ParseNumber(value, number, 16))
				options.gWorldRva = number;
			else if (argument == "--gworld-module")
				options.gWorldModule = value;
			else if (argument == "--world" && ParseNumber(value, number, 16))
				options.worldAddress = number;
			else if (argument == "--frames" && ParseNumber(value, number, 10))
				options.frames = static_cast<int>(number);
			else if (argument == "--interval" && ParseNumber(value, number, 10))
				options.intervalMilliseconds = static_cast<int>(number);
			else if (argument == "--actors" && ParseNumber(value, number, 10))
				options.maximumActors = static_cast<int>(number);
			else
			{
				std::fprintf(stderr, "Invalid option %s %s\n", arguments[index - 1], arguments[index]);
				return false;
			}
		}

		if (options.process.empty())
		{
			std::fputs("No process given. Use --process.\n", stderr);
			return false;
		}

		return true;
	}

	template <typename Object>
	uint64_t Address(const Object* object)
	{
		return reinterpret_cast<uint64_t>(object);
	}

	template <typename Component>
	void PrintLocation(const Component* componentPointer)
	{
		if constexpr (requires(const Component& component) { component.template RelativeLocation<FVector>(); })
		{
			const auto component = MDKHandler::Get<Component, UObject>(componentPointer);
			const auto location = component.template RelativeLocation<FVector>();

			std::printf("      Location        %.1f %.1f %.1f\n", static_cast<double>(location.X()), static_cast<double>(location.Y()), static_cast<double>(location.Z()));
		}
	}

	template <typename Pawn>
	void PrintPawn(const Pawn* pawnPointer)
	{
		std::printf("    Pawn              0x%llX\n", static_cast<unsigned long long>(Address(pawnPointer)));

		if (!pawnPointer)
			return;

		const auto pawn = MDKHandler::Get<Pawn, UObject>(pawnPointer);

		if constexpr (requires { pawn.template RootComponent<USceneComponent*>(); })
		{
			const auto* rootComponent = pawn.template RootComponent<USceneComponent*>();

			std::printf("      RootComponent   0x%llX\n", static_cast<unsigned long long>(Address(rootComponent)));

			if (rootComponent)
				PrintLocation(rootComponent);
		}
	}

	template <typename Controller>
	void PrintController(const Controller* controllerPointer)
	{
		std::printf("  PlayerController    0x%llX\n", static_cast<unsigned long long>(Address(controllerPointer)));

		if (!controllerPointer)
			return;

		const auto controller = MDKHandler::Get<Controller, UObject>(controllerPointer);

		if constexpr (requires { controller.template AcknowledgedPawn<APawn*>(); })
			PrintPawn(controller.template AcknowledgedPawn<APawn*>());
	}

	template <typename Player>
	void PrintPlayer(const Player* playerPointer)
	{
		const auto player = MDKHandler::Get<Player, UObject>(playerPointer);

		if constexpr (requires { player.template PlayerController<APlayerController*>(); })
			PrintController(player.template PlayerController<APlayerController*>());
	}

	template <typename GameInstance>
	void PrintLocalPlayer(const GameInstance* gameInstancePointer)
	{
		const auto gameInstance = MDKHandler::Get<GameInstance, UObject>(gameInstancePointer);

		if constexpr (requires { gameInstance.template LocalPlayers<TArray<ULocalPlayer*>>(); })
		{
			const auto localPlayers = gameInstance.template LocalPlayers<TArray<ULocalPlayer*>>();

			std::printf("  LocalPlayers        %d\n", localPlayers.Num());

			const ULocalPlayer* localPlayer = localPlayers.Get(0);

			if (localPlayer)
				PrintPlayer<UPlayer>(localPlayer);
		}
	}

	template <typename Level>
	void PrintActors(const Level& level, const int maximumActors)
	{
		if constexpr (requires { level.template Actors<TArray<AActor*>>(); })
		{
			const auto actors = level.template Actors<TArray<AActor*>>();

			std::printf("  Actors              %d\n", actors.Num());

			const auto shownActors = actors.ReadRange(0, std::min(maximumActors, actors.Num()));

			for (size_t index = 0; index < shownActors.size(); index++)
				std::printf("    [%zu] 0x%llX\n", index, static_cast<unsigned long long>(Address(shownActors[index])));
		}
		else
			std::puts("  Actors              not in this MDK (ULevel::Actors was not found when dumping)");
	}

#if MDK_HAS_LEVEL_COLLECTION
	template <typename World>
	void PrintLevelCollections(const World& world, const Options& options)
	{
		if constexpr (requires { world.template LevelCollections<TArray<FLevelCollection>>(); })
		{
			const auto collections = world.template LevelCollections<TArray<FLevelCollection>>();

			std::printf("  LevelCollections    %d\n", collections.Num());

			for (int32_t index = 0; index < collections.Num(); index++)
			{
				const auto collection = collections.Get(index);
				const auto* levelPointer = collection.template PersistentLevel<ULevel*>();

				std::printf("  [%d] PersistentLevel 0x%llX\n", index, static_cast<unsigned long long>(Address(levelPointer)));

				if (levelPointer)
					PrintActors(MDKHandler::Get<ULevel, UObject>(levelPointer), options.maximumActors);
			}
		}
	}
#endif

	void PrintObjects()
	{
		std::printf("GObjects              %d objects\n", MDKRuntime::ObjectCount());

		for (int32_t index = 0; index < 5; index++)
			std::printf("  [%d] %s\n", index, MDKRuntime::FullName(MDKRuntime::ObjectAt(index)).c_str());

		std::puts("");
	}

	uint64_t FindWorld(const Options& options, const bool runtimeReady)
	{
		if (options.worldAddress)
			return options.worldAddress;

		if (options.gWorldRva)
		{
			const uint64_t moduleBase = Memory::ModuleBaseAddress(options.gWorldModule);
			if (!moduleBase)
				return 0;

			const uint64_t worldPointerAddress = moduleBase + options.gWorldRva;

			return MDKDecryption::GWorld(Memory::Read<uint64_t>(worldPointerAddress), worldPointerAddress);
		}

		return runtimeReady ? MDKRuntime::FindWorld() : 0;
	}

	template <typename World>
	void PrintWorld(const World& world, const Options& options, const bool runtimeReady)
	{
		std::printf("UWorld                0x%llX\n", static_cast<unsigned long long>(world.Address()));

		if (runtimeReady)
			std::printf("  Name                %s\n", MDKRuntime::FullName(world.Address()).c_str());

#if MDK_HAS_LEVEL_COLLECTION
		PrintLevelCollections(world, options);
#endif

		if constexpr (requires { world.template PersistentLevel<ULevel*>(); })
		{
			const auto* levelPointer = world.template PersistentLevel<ULevel*>();

			std::printf("  PersistentLevel     0x%llX\n", static_cast<unsigned long long>(Address(levelPointer)));

			if (levelPointer)
				PrintActors(MDKHandler::Get<ULevel, UObject>(levelPointer), options.maximumActors);
		}
		else
			std::puts("  PersistentLevel     not in this MDK");

		if constexpr (requires { world.template OwningGameInstance<UGameInstance*>(); })
		{
			const auto* gameInstance = world.template OwningGameInstance<UGameInstance*>();

			std::printf("  OwningGameInstance  0x%llX\n", static_cast<unsigned long long>(Address(gameInstance)));

			if (gameInstance)
				PrintLocalPlayer(gameInstance);
		}
		else
			std::puts("  OwningGameInstance  not in this MDK");
	}
}

int main(int argumentCount, char** arguments)
{
	Options options;

	if (!ParseOptions(argumentCount, arguments, options))
	{
		PrintUsage();
		return 1;
	}

	const auto attached = Memory::Attach(options.process);

	if (!attached)
	{
		std::fprintf(stderr, "Couldn't attach to %s: %s\n", options.process.c_str(), Memory::Describe(attached.error()));
		return 1;
	}

	std::printf("Attached to %s (PID %u), base 0x%llX\n\n", Memory::ProcessName().c_str(), Memory::ProcessId(), static_cast<unsigned long long>(Memory::BaseAddress()));

	const bool runtimeReady = MDKRuntime::Initialize();

	if (runtimeReady)
		PrintObjects();
	else
		std::puts("GObjects and GNames couldn't be read; object names and the world search are unavailable\n");

	if (!options.worldAddress && !options.gWorldRva && !runtimeReady)
	{
		std::fputs("No world to read. Use --gworld or --world.\n", stderr);
		Memory::Detach();
		return 1;
	}

	const bool searchWorld = !options.worldAddress && !options.gWorldRva;
	const uint64_t foundWorld = searchWorld ? MDKRuntime::FindWorld() : 0;

	for (int frame = 0; frame < options.frames; frame++)
	{
		MDKHandler::NewFrame();

		const uint64_t readsBefore = Memory::ReadCount();
		const uint64_t worldAddress = searchWorld ? foundWorld : FindWorld(options, runtimeReady);

		const auto world = MDKHandler::Get<UWorld, UObject>(worldAddress);

		if (!world)
			std::printf("UWorld 0x%llX could not be read\n", static_cast<unsigned long long>(worldAddress));
		else
			PrintWorld(world, options, runtimeReady);

		std::printf("\nFrame %d: %llu reads, %zu cached objects\n\n", frame + 1, static_cast<unsigned long long>(Memory::ReadCount() - readsBefore), MDKHandler::CacheSize());

		if (frame + 1 < options.frames)
			std::this_thread::sleep_for(std::chrono::milliseconds(options.intervalMilliseconds));
	}

	Memory::Detach();
	return 0;
}
